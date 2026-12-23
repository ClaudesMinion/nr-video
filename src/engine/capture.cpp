#include "capture.hpp"
#include <drm/drm_fourcc.h>
#include <linux/dma-buf.h>
#include <poll.h>
#include <spa/param/format-utils.h>
#include <spa/pod/builder.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace nrv {

static VkFormat vk_format(uint32_t f) {
    switch (f) {
        case SPA_VIDEO_FORMAT_BGRA: case SPA_VIDEO_FORMAT_BGRx: return VK_FORMAT_B8G8R8A8_UNORM;
        case SPA_VIDEO_FORMAT_RGBA: case SPA_VIDEO_FORMAT_RGBx: return VK_FORMAT_R8G8B8A8_UNORM;
        default: return VK_FORMAT_UNDEFINED;
    }
}

Capture::Capture(Gpu& gpu) : gpu_(gpu) {
    pw_init(nullptr, nullptr);
    loop_ = pw_loop_new(nullptr);
    context_ = pw_context_new(loop_, nullptr, 0);
    core_ = pw_context_connect(context_, nullptr, 0);
    if (!core_) throw std::runtime_error("PipeWire is not running");
    pw_loop_enter(loop_);
    // the memory layouts this GPU can read in both byte orders, one plane
    VkDrmFormatModifierPropertiesListEXT l{VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT};
    VkFormatProperties2 p{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &l};
    vkGetPhysicalDeviceFormatProperties2(gpu.physical, VK_FORMAT_B8G8R8A8_UNORM, &p);
    std::vector<VkDrmFormatModifierPropertiesEXT> m(l.drmFormatModifierCount);
    l.pDrmFormatModifierProperties = m.data();
    vkGetPhysicalDeviceFormatProperties2(gpu.physical, VK_FORMAT_B8G8R8A8_UNORM, &p);
    for (auto& x : m)
        if (x.drmFormatModifierPlaneCount == 1 && (x.drmFormatModifierTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
            modifiers_.push_back(x.drmFormatModifier);
}

Capture::~Capture() {
    stop();
    pw_core_disconnect(core_);
    pw_context_destroy(context_);
    pw_loop_leave(loop_);
    pw_loop_destroy(loop_);
}

int Capture::fd() const { return pw_loop_get_fd(loop_); }
void Capture::dispatch() { while (pw_loop_iterate(loop_, 0) > 0) {} }

void Capture::start(uint32_t node) {
    static const pw_stream_events events = [] {
        pw_stream_events e{};
        e.version = PW_VERSION_STREAM_EVENTS;
        e.state_changed = s_state; e.param_changed = s_param; e.remove_buffer = s_remove;
        return e;
    }();
    stop();
    stream_ = pw_stream_new(core_, "nr-video", pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Screen", nullptr));
    pw_stream_add_listener(stream_, &hook_, &events, this);
    uint8_t mem[8192];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(mem, sizeof mem);
    spa_pod_frame f, c;
    spa_pod_builder_push_object(&b, &f, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
    spa_pod_builder_add(&b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
                        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
                        SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_BGRx,
                                                                         SPA_VIDEO_FORMAT_RGBA, SPA_VIDEO_FORMAT_RGBx), 0);
    spa_pod_builder_prop(&b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY | SPA_POD_PROP_FLAG_DONT_FIXATE);
    spa_pod_builder_push_choice(&b, &c, SPA_CHOICE_Enum, 0);
    spa_pod_builder_long(&b, int64_t(modifiers_.at(0)));
    for (auto m : modifiers_) spa_pod_builder_long(&b, int64_t(m));
    spa_pod_builder_pop(&b, &c);
    const spa_rectangle s0 = SPA_RECTANGLE(1920, 1080), s1 = SPA_RECTANGLE(1, 1), s2 = SPA_RECTANGLE(16384, 16384);
    const spa_fraction r0 = SPA_FRACTION(0, 1), r1 = SPA_FRACTION(240, 1);
    spa_pod_builder_add(&b, SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&s0, &s1, &s2),
                        SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&r0),
                        SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&r1, &r0, &r1), 0);
    const spa_pod* params[1] = {static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &f))};
    if (pw_stream_connect(stream_, PW_DIRECTION_INPUT, node, pw_stream_flags(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_DONT_RECONNECT), params, 1) < 0)
        throw std::runtime_error("the window's video stream could not be opened");
}

void Capture::stop() {
    if (!stream_) return;
    release();
    vkQueueWaitIdle(gpu_.queue);
    pw_stream_destroy(stream_);   // calls s_remove for each buffer
    stream_ = nullptr;
    for (auto& [b, i] : images_) gpu_.free(i);
    images_.clear();
    info_ = {};
}

void Capture::s_state(void* d, pw_stream_state, pw_stream_state now, const char* error) {
    auto* self = static_cast<Capture*>(d);
    if (now == PW_STREAM_STATE_ERROR && self->on_error) self->on_error(error ? error : "stream error");
}

void Capture::s_param(void* d, uint32_t id, const spa_pod* p) {
    auto* self = static_cast<Capture*>(d);
    if (!p || id != SPA_PARAM_Format) return;
    if (spa_format_video_raw_parse(p, &self->info_) < 0) return;
    uint8_t mem[1024];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(mem, sizeof mem);
    const spa_pod* params[2] = {static_cast<const spa_pod*>(spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8), SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(1 << SPA_DATA_DmaBuf))),
        static_cast<const spa_pod*>(spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header), SPA_PARAM_META_size, SPA_POD_Int(sizeof(spa_meta_header))))};
    pw_stream_update_params(self->stream_, params, 2);
}

void Capture::s_remove(void* d, pw_buffer* b) {
    auto* self = static_cast<Capture*>(d);
    if (self->held_ == b) self->held_ = nullptr;
    if (auto i = self->images_.find(b); i != self->images_.end()) {
        vkQueueWaitIdle(self->gpu_.queue);
        self->gpu_.free(i->second);
        self->images_.erase(i);
    }
}

Image Capture::import(const spa_buffer* b) {
    const auto& d = b->datas[0];
    if (d.type != SPA_DATA_DmaBuf) throw std::runtime_error("the window's stream is not in GPU memory");
    Image i;
    i.w = info_.size.width; i.h = info_.size.height; i.format = vk_format(info_.format);
    if (!i.format) throw std::runtime_error("unknown pixel format in the window's stream");
    VkSubresourceLayout plane{};
    plane.offset = d.chunk->offset; plane.rowPitch = VkDeviceSize(d.chunk->stride);
    VkImageDrmFormatModifierExplicitCreateInfoEXT mi{VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT};
    mi.drmFormatModifier = info_.modifier; mi.drmFormatModifierPlaneCount = 1; mi.pPlaneLayouts = &plane;
    VkExternalMemoryImageCreateInfo ei{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, &mi, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ei};
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = i.format; ci.extent = {i.w, i.h, 1}; ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT; ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    NRV_CHECK(vkCreateImage(gpu_.device, &ci, nullptr, &i.handle));
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(gpu_.device, i.handle, &r);
    const auto props = PFN_vkGetMemoryFdPropertiesKHR(vkGetDeviceProcAddr(gpu_.device, "vkGetMemoryFdPropertiesKHR"));
    VkMemoryFdPropertiesKHR fp{VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
    NRV_CHECK(props(gpu_.device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, int(d.fd), &fp));
    VkMemoryDedicatedAllocateInfo di{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, i.handle, {}};
    VkImportMemoryFdInfoKHR ii{VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, &di, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, dup(int(d.fd))};
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ii, r.size, gpu_.memory_type(r.memoryTypeBits & fp.memoryTypeBits, 0)};
    if (const VkResult e = vkAllocateMemory(gpu_.device, &ai, nullptr, &i.memory); e != VK_SUCCESS) { close(ii.fd); gpu_.free(i); check(e, "importing the window's picture"); }
    NRV_CHECK(vkBindImageMemory(gpu_.device, i.handle, i.memory, 0));
    i.view = gpu_.make_view(i.handle, i.format);
    i.layout = VK_IMAGE_LAYOUT_GENERAL;   // foreign pictures are read as they are
    return i;
}

Image* Capture::take(uint32_t& w, uint32_t& h) {
    if (!stream_) return nullptr;
    pw_buffer* newest = nullptr;
    while (pw_buffer* b = pw_stream_dequeue_buffer(stream_)) {
        const auto& d = b->buffer->datas[0];
        if (d.chunk->flags & SPA_CHUNK_FLAG_CORRUPTED || !d.chunk->stride) { pw_stream_queue_buffer(stream_, b); continue; }
        if (newest) pw_stream_queue_buffer(stream_, newest);
        newest = b;
    }
    if (!newest) return nullptr;
    release();
    held_ = newest;
    const auto* head = static_cast<const spa_meta_header*>(spa_buffer_find_meta_data(newest->buffer, SPA_META_Header, sizeof(spa_meta_header)));
    pts_ = head ? head->pts : 0;
    // wait until KWin has finished drawing it
    dma_buf_export_sync_file s{DMA_BUF_SYNC_READ, -1};
    if (!ioctl(int(newest->buffer->datas[0].fd), DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &s)) {
        pollfd p{s.fd, POLLIN, 0};
        ::poll(&p, 1, 100);
        close(s.fd);
    }
    auto it = images_.find(newest);
    if (it == images_.end()) it = images_.emplace(newest, import(newest->buffer)).first;
    w = it->second.w; h = it->second.h;
    return &it->second;
}

void Capture::release() {
    if (held_ && stream_) pw_stream_queue_buffer(stream_, held_);
    held_ = nullptr;
}

}  // namespace nrv
