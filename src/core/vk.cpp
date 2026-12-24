#include "vk.hpp"
#include "amdnr_vk.h"
#include "catch.h"
#include <cstring>

namespace nrv {

static VkImageAspectFlags aspect(VkFormat f) { return f == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT; }

void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::string(what) + " failed: VkResult " + std::to_string(r));
}

void Gpu::create(bool wayland, bool layer) {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "NR Video";
    app.apiVersion = VK_API_VERSION_1_3;
    std::vector<const char*> iext;
    if (wayland) {
        iext = {"VK_KHR_surface", "VK_KHR_wayland_surface"};
        uint32_t n = 0; vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> have(n); vkEnumerateInstanceExtensionProperties(nullptr, &n, have.data());
        for (auto& h : have) if (!std::strcmp(h.extensionName, "VK_EXT_swapchain_colorspace")) iext.push_back("VK_EXT_swapchain_colorspace");   // HDR10
    }
    if (layer) { if (!wayland) iext.push_back("VK_KHR_surface"); iext.push_back("VK_EXT_headless_surface"); }
    VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ii.pApplicationInfo = &app;
    ii.enabledExtensionCount = uint32_t(iext.size());
    ii.ppEnabledExtensionNames = iext.data();
    static const char* const ours = NRV_CATCH_LAYER;
    if (layer) { ii.enabledLayerCount = 1; ii.ppEnabledLayerNames = &ours; }
    layered = layer;
    VkResult made = vkCreateInstance(&ii, nullptr, &instance);
    if (made == VK_ERROR_LAYER_NOT_PRESENT && layer) { ii.enabledLayerCount = 0; layered = false; made = vkCreateInstance(&ii, nullptr, &instance); }
    check(made, "vkCreateInstance");

    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(instance, &n, devs.data());
    for (auto d : devs) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        if (p.vendorID != 0x1002 || p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) continue;
        if (physical && p.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) continue;
        physical = d; name = p.deviceName; timestamp_ns = p.limits.timestampPeriod;
    }
    if (!physical) throw std::runtime_error("no AMD GPU found");
    vkGetPhysicalDeviceMemoryProperties(physical, &mem);

    vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, nullptr);
    std::vector<VkQueueFamilyProperties> q(n);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, q.data());
    family = ~0u;
    for (uint32_t i = 0; i < n && family == ~0u; ++i)
        if ((q[i].queueFlags & (VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT)) == (VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT)) family = i;
    if (family == ~0u) throw std::runtime_error("no graphics and compute queue");
    show_family = family;
    for (uint32_t i = 0; i < n && show_family == family; ++i)
        if ((q[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && !(q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) show_family = i;

    uint32_t en = 0;
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &en, nullptr);
    std::vector<VkExtensionProperties> have(en);
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &en, have.data());
    const auto has = [&](const char* e) { for (auto& h : have) if (!std::strcmp(h.extensionName, e)) return true; return false; };
    std::vector<const char*> ext;
    uint32_t an = 0;
    const char* const* ae = amdnr_device_extensions(physical, &an);
    ext.assign(ae, ae + an);
    std::vector<const char*> need = {"VK_KHR_push_descriptor", "VK_EXT_descriptor_buffer", "VK_KHR_external_memory_fd",
                                     "VK_EXT_external_memory_dma_buf", "VK_EXT_image_drm_format_modifier"};
    if (wayland || layer) need.push_back("VK_KHR_swapchain");
    if (wayland && has("VK_EXT_hdr_metadata")) need.push_back("VK_EXT_hdr_metadata");
    for (auto e : need) {
        if (!has(e)) throw std::runtime_error(std::string("the GPU driver lacks ") + e);
        ext.push_back(e);
    }

    // Every feature these structures offer on this device is switched on: both libraries want many of them.
    VkPhysicalDeviceDescriptorBufferFeaturesEXT db{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT};
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR cm{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR, &db};
    VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &cm};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f11};
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &f12};
    void* chain = &f13;
    VkPhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR wm{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_FEATURES_KHR};
    VkPhysicalDevicePipelineRobustnessFeaturesEXT pr{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_FEATURES_EXT};
    VkPhysicalDevicePipelineBinaryFeaturesKHR pb{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_BINARY_FEATURES_KHR};
    VkPhysicalDeviceMaintenance5FeaturesKHR m5{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR};
    VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR sd{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR};
    const auto add = [&](const char* e, auto& s) {
        for (auto x : ext) if (!std::strcmp(x, e)) { s.pNext = chain; chain = &s; return; }
    };
    add("VK_KHR_workgroup_memory_explicit_layout", wm);
    add("VK_EXT_pipeline_robustness", pr);
    add("VK_KHR_pipeline_binary", pb);
    add("VK_KHR_maintenance5", m5);
    if (has("VK_KHR_compute_shader_derivatives")) { ext.push_back("VK_KHR_compute_shader_derivatives"); add("VK_KHR_compute_shader_derivatives", sd); }   // FSR 4
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, chain};
    vkGetPhysicalDeviceFeatures2(physical, &f);
    f.features.robustBufferAccess = VK_FALSE;
    f13.robustImageAccess = VK_FALSE;
    db.descriptorBufferCaptureReplay = VK_FALSE;
    f12.bufferDeviceAddressCaptureReplay = VK_FALSE;

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qi[2]{{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}, {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}};
    qi[0].queueFamilyIndex = family; qi[1].queueFamilyIndex = show_family;
    for (auto& x : qi) { x.queueCount = 1; x.pQueuePriorities = &prio; }
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f};
    di.queueCreateInfoCount = show_family == family ? 1 : 2; di.pQueueCreateInfos = qi;
    di.enabledExtensionCount = uint32_t(ext.size()); di.ppEnabledExtensionNames = ext.data();
    NRV_CHECK(vkCreateDevice(physical, &di, nullptr, &device));
    vkGetDeviceQueue(device, family, 0, &queue);
    vkGetDeviceQueue(device, show_family, 0, &show_queue);
    push_descriptors = PFN_vkCmdPushDescriptorSetKHR(vkGetDeviceProcAddr(device, "vkCmdPushDescriptorSetKHR"));

    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    NRV_CHECK(vkCreateSampler(device, &si, nullptr, &linear));
}

void Gpu::destroy() {
    if (linear) vkDestroySampler(device, linear, nullptr);
    if (device) vkDestroyDevice(device, nullptr);
    if (instance) vkDestroyInstance(instance, nullptr);
    *this = {};
}

uint32_t Gpu::memory_type(uint32_t bits, VkMemoryPropertyFlags want) const {
    for (uint32_t i = 0; i < mem.memoryTypeCount; ++i)
        if ((bits >> i & 1) && (mem.memoryTypes[i].propertyFlags & want) == want) return i;
    throw std::runtime_error("no fitting memory type");
}

VkImageView Gpu::make_view(VkImage image, VkFormat f) {
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = image; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = f;
    vi.subresourceRange = {aspect(f), 0, 1, 0, 1};
    VkImageView v;
    NRV_CHECK(vkCreateImageView(device, &vi, nullptr, &v));
    return v;
}

Image Gpu::image(uint32_t w, uint32_t h, VkFormat f, VkImageUsageFlags usage, bool shared) {
    Image i;
    i.w = w; i.h = h; i.format = f;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = f; ci.extent = {w, h, 1};
    ci.mipLevels = ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.usage = usage;
    const uint32_t both[2] = {family, show_family};
    if (shared && family != show_family) { ci.sharingMode = VK_SHARING_MODE_CONCURRENT; ci.queueFamilyIndexCount = 2; ci.pQueueFamilyIndices = both; }
    NRV_CHECK(vkCreateImage(device, &ci, nullptr, &i.handle));
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(device, i.handle, &r);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = r.size;
    ai.memoryTypeIndex = memory_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    NRV_CHECK(vkAllocateMemory(device, &ai, nullptr, &i.memory));
    NRV_CHECK(vkBindImageMemory(device, i.handle, i.memory, 0));
    i.view = make_view(i.handle, f);
    return i;
}

void Gpu::free(Image& i) {
    if (i.view) vkDestroyImageView(device, i.view, nullptr);
    if (i.handle) vkDestroyImage(device, i.handle, nullptr);
    if (i.memory) vkFreeMemory(device, i.memory, nullptr);
    i = {};
}

Buffer Gpu::buffer(VkDeviceSize bytes, VkBufferUsageFlags usage) {
    Buffer b;
    b.bytes = bytes;
    VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = bytes; ci.usage = usage;
    NRV_CHECK(vkCreateBuffer(device, &ci, nullptr, &b.handle));
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(device, b.handle, &r);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = r.size;
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    try { ai.memoryTypeIndex = memory_type(r.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT); }
    catch (const std::exception&) { ai.memoryTypeIndex = memory_type(r.memoryTypeBits, host); }
    NRV_CHECK(vkAllocateMemory(device, &ai, nullptr, &b.memory));
    NRV_CHECK(vkBindBufferMemory(device, b.handle, b.memory, 0));
    NRV_CHECK(vkMapMemory(device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped));
    return b;
}

void Gpu::free(Buffer& b) {
    if (b.handle) vkDestroyBuffer(device, b.handle, nullptr);
    if (b.memory) vkFreeMemory(device, b.memory, nullptr);
    b = {};
}

void to_layout(VkCommandBuffer cmd, Image& i, VkImageLayout layout) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = i.layout; b.newLayout = layout;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = i.handle;
    b.subresourceRange = {aspect(i.format), 0, 1, 0, 1};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = 1; d.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &d);
    i.layout = layout;
}

void barrier(VkCommandBuffer cmd) {
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.memoryBarrierCount = 1; d.pMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

void Kernel::create(const Gpu& gpu, const uint32_t* spirv, size_t bytes, const char* k, uint32_t pb) {
    kinds = k; push_bytes = pb;
    std::vector<VkDescriptorSetLayoutBinding> b;
    for (size_t i = 0; i < kinds.size(); ++i) {
        VkDescriptorSetLayoutBinding x{};
        x.binding = uint32_t(i); x.descriptorCount = 1; x.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        x.descriptorType = kinds[i] == 't' ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                         : kinds[i] == 'i' ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        b.push_back(x);
    }
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = uint32_t(b.size()); li.pBindings = b.data();
    NRV_CHECK(vkCreateDescriptorSetLayout(gpu.device, &li, nullptr, &set_layout));
    VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT, 0, pb};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1; pi.pSetLayouts = &set_layout;
    pi.pushConstantRangeCount = pb ? 1 : 0; pi.pPushConstantRanges = &pc;
    NRV_CHECK(vkCreatePipelineLayout(gpu.device, &pi, nullptr, &layout));
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = bytes; mi.pCode = spirv;
    VkShaderModule m;
    NRV_CHECK(vkCreateShaderModule(gpu.device, &mi, nullptr, &m));
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = layout;
    const VkResult r = vkCreateComputePipelines(gpu.device, nullptr, 1, &ci, nullptr, &pipeline);
    vkDestroyShaderModule(gpu.device, m, nullptr);
    NRV_CHECK(r);
}

void Kernel::destroy(const Gpu& gpu) {
    if (pipeline) vkDestroyPipeline(gpu.device, pipeline, nullptr);
    if (layout) vkDestroyPipelineLayout(gpu.device, layout, nullptr);
    if (set_layout) vkDestroyDescriptorSetLayout(gpu.device, set_layout, nullptr);
    *this = {};
}

void Kernel::run(const Gpu& gpu, VkCommandBuffer cmd, const std::vector<Bind>& binds, const void* push, uint32_t gx, uint32_t gy) const {
    std::vector<VkDescriptorImageInfo> ii(binds.size());
    std::vector<VkDescriptorBufferInfo> bi(binds.size());
    std::vector<VkWriteDescriptorSet> w(binds.size());
    for (size_t k = 0; k < binds.size(); ++k) {
        w[k] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[k].dstBinding = uint32_t(k); w[k].descriptorCount = 1;
        if (binds[k].buffer) {
            bi[k] = {binds[k].buffer->handle, 0, VK_WHOLE_SIZE};
            w[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; w[k].pBufferInfo = &bi[k];
        } else {
            ii[k] = {gpu.linear, binds[k].image->view, binds[k].image->layout};
            w[k].descriptorType = binds[k].storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[k].pImageInfo = &ii[k];
        }
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    gpu.push_descriptors(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, uint32_t(w.size()), w.data());
    if (push_bytes) vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes, push);
    vkCmdDispatch(cmd, gx, gy, 1);
    barrier(cmd);
}

}  // namespace nrv
