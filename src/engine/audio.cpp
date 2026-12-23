#include "audio.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/latency-utils.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>
#include <unistd.h>

namespace nrv {

void DelayLine::aim(double s) { aim_.store(std::clamp(s, 0.0, 0.5), std::memory_order_relaxed); }

void DelayLine::run(const float* const in[], float* const out[], int n) {
    const double want = std::round(aim_.load(std::memory_order_relaxed) * rate_);   // ends on whole samples: no filtering at rest
    if (want != to_) { from_ = at_; to_ = want; place_ = 0; }
    const double step = 1.0 / (kGlide * rate_);
    for (int i = 0; i < n; ++i) {
        for (int c = 0; c < kChannels; ++c) ring_[c][write_] = in[c] ? in[c][i] : 0.0f;
        if (place_ < 1) {
            place_ = std::min(1.0, place_ + step);
            at_ = place_ >= 1 ? to_ : from_ + (to_ - from_) * (0.5 - 0.5 * std::cos(M_PI * place_));
        }
        // two samples of its own, for the curve through four neighbours
        const double back = at_ + 2.0;
        const int whole = int(back);
        const float f = float(back - whole);
        for (int c = 0; c < kChannels; ++c) {
            const auto at = [&](int k) { return ring_[c][(write_ - whole - k) & (kSize - 1)]; };
            if (f == 0) { out[c][i] = at(0); continue; }
            const float a = at(-1), b = at(0), d = at(1), e = at(2);
            out[c][i] = b + 0.5f * f * (d - a + f * (2 * a - 5 * b + 4 * d - e + f * (3 * (b - d) + e - a)));
        }
        write_ = (write_ + 1) & (kSize - 1);
    }
    shown_.store(at_ / rate_, std::memory_order_relaxed);
}

struct AudioHold::Impl {
    pw_thread_loop* loop{};
    pw_context* context{};
    pw_core* core{};
    pw_registry* registry{};
    pw_metadata* metadata{};
    pw_stream *in{}, *out{};
    spa_hook on_registry{}, on_in{}, on_out{};
    DelayLine line;
    struct Stream { uint32_t client; bool held, ran; };   // ran: its sound has begun; moving it any earlier can leave it stuck
    struct Target { std::string type, value; };
    std::map<uint32_t, Stream> streams;
    std::map<uint32_t, int> clients;        // PipeWire client -> process
    std::map<uint32_t, Target> targets;     // where other programs (or the user) sent each stream
    spa_hook on_metadata{};
    int pid = 0;
    bool told = false;
    std::string name = "nr-video-sound-" + std::to_string(getpid());

    static bool child_of(int pid, int ancestor) {
        for (int k = 0; pid > 1 && k < 32; ++k) {
            if (pid == ancestor) return true;
            std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
            std::string s;
            std::getline(f, s);
            const auto e = s.rfind(')');
            if (e == std::string::npos || std::sscanf(s.c_str() + e + 1, " %*c %d", &pid) != 1) return false;
        }
        return false;
    }
    void sort() {   // hold what belongs to the player, let go of the rest
        if (!metadata) return;
        for (auto& [id, s] : streams) {
            const auto c = clients.find(s.client);
            const bool want = pid && s.ran && c != clients.end() && child_of(c->second, pid);
            if (want == s.held) continue;
            s.held = want;
            if (want) { pw_metadata_set_property(metadata, id, "target.object", "Spa:String", name.c_str()); continue; }
            const auto t = targets.find(id);   // back to where it was
            if (t == targets.end()) pw_metadata_set_property(metadata, id, "target.object", nullptr, nullptr);
            else pw_metadata_set_property(metadata, id, "target.object", t->second.type.empty() ? nullptr : t->second.type.c_str(), t->second.value.c_str());
        }
    }
    static int s_property(void* d, uint32_t id, const char* key, const char* type, const char* value) {
        auto* p = static_cast<Impl*>(d);
        if (id == PW_ID_CORE || (key && std::strcmp(key, "target.object"))) return 0;
        if (!key || !value) p->targets.erase(id);
        else if (p->name != value) p->targets[id] = {type ? type : "", value};
        return 0;
    }
    // One object of the sound server, bound to read its full information.
    struct Look { Impl* p; uint32_t id; pw_proxy* proxy; spa_hook hook, gone; };
    Look* look(uint32_t id, const char* type, uint32_t version) {
        auto* l = new Look{this, id, static_cast<pw_proxy*>(pw_registry_bind(registry, id, type, version, 0)), {}, {}};
        static const pw_proxy_events gone = [] {
            pw_proxy_events e{};
            e.version = PW_VERSION_PROXY_EVENTS;
            e.removed = [](void* d) { pw_proxy_destroy(static_cast<Look*>(d)->proxy); };
            e.destroy = [](void* d) { auto* l = static_cast<Look*>(d); spa_hook_remove(&l->hook); spa_hook_remove(&l->gone); delete l; };
            return e;
        }();
        pw_proxy_add_listener(l->proxy, &l->gone, &gone, l);
        return l;
    }
    static void s_global(void* d, uint32_t id, uint32_t, const char* type, uint32_t, const spa_dict* props) {
        auto* p = static_cast<Impl*>(d);
        if (!props) return;
        if (!std::strcmp(type, PW_TYPE_INTERFACE_Metadata)) {
            const char* n = spa_dict_lookup(props, PW_KEY_METADATA_NAME);
            if (n && !std::strcmp(n, "default") && !p->metadata) {
                p->metadata = static_cast<pw_metadata*>(pw_registry_bind(p->registry, id, type, PW_VERSION_METADATA, 0));
                static const pw_metadata_events events{PW_VERSION_METADATA_EVENTS, s_property};
                pw_metadata_add_listener(p->metadata, &p->on_metadata, &events, p);
                p->sort();
            }
        } else if (!std::strcmp(type, PW_TYPE_INTERFACE_Node)) {
            const char* c = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
            const char* n = spa_dict_lookup(props, PW_KEY_NODE_NAME);
            if (!c || std::strcmp(c, "Stream/Output/Audio") || (n && p->name + "-out" == n)) return;
            const char* k = spa_dict_lookup(props, PW_KEY_CLIENT_ID);
            if (!k) return;
            p->streams[id] = {uint32_t(std::atoi(k)), false, false};
            static const pw_node_events events = [] {
                pw_node_events e{};
                e.version = PW_VERSION_NODE_EVENTS;
                e.info = [](void* d, const pw_node_info* i) {
                    auto* l = static_cast<Look*>(d);
                    const auto s = l->p->streams.find(l->id);
                    if (i->state != PW_NODE_STATE_RUNNING || s == l->p->streams.end() || s->second.ran) return;
                    s->second.ran = true;
                    l->p->sort();
                };
                return e;
            }();
            auto* l = p->look(id, type, PW_VERSION_NODE);
            pw_node_add_listener(reinterpret_cast<pw_node*>(l->proxy), &l->hook, &events, l);
        } else if (!std::strcmp(type, PW_TYPE_INTERFACE_Client)) {
            // Players that speak PulseAudio (browsers) all share one connection owner; the real program is only in the client's full information.
            auto* l = p->look(id, type, PW_VERSION_CLIENT);
            static const pw_client_events events = [] {
                pw_client_events e{};
                e.version = PW_VERSION_CLIENT_EVENTS;
                e.info = [](void* d, const pw_client_info* i) {
                    auto* l = static_cast<Look*>(d);
                    if (!i->props) return;
                    const char* s = spa_dict_lookup(i->props, PW_KEY_APP_PROCESS_ID);
                    const char* api = spa_dict_lookup(i->props, PW_KEY_CLIENT_API);
                    const char* sec = spa_dict_lookup(i->props, PW_KEY_SEC_PID);
                    if (sec && !(api && !std::strcmp(api, "pipewire-pulse"))) s = sec;   // what the system says beats what the program says
                    if (!s) return;
                    l->p->clients[l->id] = std::atoi(s);
                    l->p->sort();
                };
                return e;
            }();
            pw_client_add_listener(reinterpret_cast<pw_client*>(l->proxy), &l->hook, &events, l);
        }
    }
    static void s_remove(void* d, uint32_t id) { auto* p = static_cast<Impl*>(d); p->streams.erase(id); p->clients.erase(id); p->targets.erase(id); }

    static void s_in(void* d) { pw_stream_trigger_process(static_cast<Impl*>(d)->out); }
    static void s_out(void* d) {
        auto* p = static_cast<Impl*>(d);
        pw_buffer* i = nullptr;
        while (pw_buffer* b = pw_stream_dequeue_buffer(p->in)) { if (i) pw_stream_queue_buffer(p->in, i); i = b; }
        pw_buffer* o = pw_stream_dequeue_buffer(p->out);
        if (o && o->buffer->n_datas >= 2) {
            auto* ob = o->buffer;
            uint32_t n = ob->datas[0].maxsize / 4;
            const float* src[2] = {};
            if (i && i->buffer->n_datas >= 2) {
                n = std::min(n, i->buffer->datas[0].chunk->size / 4);
                for (int c = 0; c < 2; ++c) src[c] = reinterpret_cast<const float*>(static_cast<const char*>(i->buffer->datas[c].data) + i->buffer->datas[c].chunk->offset);
            } else if (o->requested) n = std::min<uint32_t>(n, uint32_t(o->requested));
            float* dst[2] = {static_cast<float*>(ob->datas[0].data), static_cast<float*>(ob->datas[1].data)};
            if (dst[0] && dst[1]) p->line.run(src, dst, int(n));
            for (int c = 0; c < 2; ++c) { ob->datas[c].chunk->offset = 0; ob->datas[c].chunk->stride = 4; ob->datas[c].chunk->size = n * 4; }
        }
        if (i) pw_stream_queue_buffer(p->in, i);
        if (o) pw_stream_queue_buffer(p->out, o);
    }
    // Each side learns the other's latency, so the player still knows how far away the real output is; the hold is not mentioned.
    void pass(uint32_t id, const spa_pod* param, pw_stream* other) {
        if (id == SPA_PARAM_Latency && param) {
            spa_latency_info l;
            if (spa_latency_parse(param, &l) < 0) return;
            uint8_t mem[1024];
            spa_pod_builder b = SPA_POD_BUILDER_INIT(mem, sizeof mem);
            const spa_pod* q[1] = {static_cast<const spa_pod*>(spa_latency_build(&b, SPA_PARAM_Latency, &l))};
            pw_stream_update_params(other, q, 1);
        }
    }
    static void s_in_param(void* d, uint32_t id, const spa_pod* q) {
        auto* p = static_cast<Impl*>(d);
        spa_audio_info_raw r{};
        if (id == SPA_PARAM_Format && q && spa_format_audio_raw_parse(q, &r) >= 0 && r.rate) p->line.rate(r.rate);
        p->pass(id, q, p->out);
    }
    static void s_out_state(void* d, pw_stream_state, pw_stream_state now, const char*) {
        float full[2] = {1, 1};   // said once, or volume mixers show our stream at 0 %
        if (auto* p = static_cast<Impl*>(d); now == PW_STREAM_STATE_STREAMING && !p->told) { p->told = true; pw_stream_set_control(p->out, SPA_PROP_channelVolumes, 2, full, 0); }
    }
    static void s_out_param(void* d, uint32_t id, const spa_pod* q) { auto* p = static_cast<Impl*>(d); p->pass(id, q, p->in); }
};

AudioHold::AudioHold() : p_(std::make_unique<Impl>()) {
    auto& p = *p_;
    pw_init(nullptr, nullptr);
    p.loop = pw_thread_loop_new("nr-video-sound", nullptr);
    pw_thread_loop_lock(p.loop);
    pw_thread_loop_start(p.loop);
    p.context = pw_context_new(pw_thread_loop_get_loop(p.loop), nullptr, 0);
    p.core = pw_context_connect(p.context, nullptr, 0);
    if (!p.core) { pw_thread_loop_unlock(p.loop); return; }
    static const pw_stream_events ie = [] { pw_stream_events e{}; e.version = PW_VERSION_STREAM_EVENTS; e.process = Impl::s_in; e.param_changed = Impl::s_in_param; return e; }();
    static const pw_stream_events oe = [] { pw_stream_events e{}; e.version = PW_VERSION_STREAM_EVENTS; e.process = Impl::s_out; e.param_changed = Impl::s_out_param; e.state_changed = Impl::s_out_state; return e; }();
    p.in = pw_stream_new(p.core, "nr-video-sound", pw_properties_new(PW_KEY_NODE_NAME, p.name.c_str(), PW_KEY_NODE_DESCRIPTION, "NR Video sound", PW_KEY_MEDIA_CLASS, "Audio/Sink/Internal",
        PW_KEY_NODE_GROUP, p.name.c_str(), PW_KEY_NODE_LINK_GROUP, p.name.c_str(), PW_KEY_NODE_VIRTUAL, "true", nullptr));
    auto* op = pw_properties_new(PW_KEY_NODE_NAME, (p.name + "-out").c_str(), PW_KEY_NODE_DESCRIPTION, "NR Video sound", PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback",
        PW_KEY_MEDIA_ROLE, "Movie", PW_KEY_NODE_GROUP, p.name.c_str(), PW_KEY_NODE_LINK_GROUP, p.name.c_str(), PW_KEY_NODE_PASSIVE, "true", "state.restore-props", "false", "state.restore-target", "false", nullptr);
    if (const char* t = std::getenv("NR_VIDEO_AUDIO_OUT")) pw_properties_set(op, PW_KEY_TARGET_OBJECT, t);
    p.out = pw_stream_new(p.core, "nr-video-sound-out", op);
    pw_stream_add_listener(p.in, &p.on_in, &ie, &p);
    pw_stream_add_listener(p.out, &p.on_out, &oe, &p);
    spa_audio_info_raw f{};
    f.format = SPA_AUDIO_FORMAT_F32P; f.channels = 2; f.position[0] = SPA_AUDIO_CHANNEL_FL; f.position[1] = SPA_AUDIO_CHANNEL_FR;
    uint8_t mem[1024];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(mem, sizeof mem);
    const spa_pod* q[1] = {spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &f)};
    const auto flags = PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS;
    pw_stream_connect(p.in, PW_DIRECTION_INPUT, PW_ID_ANY, pw_stream_flags(flags | PW_STREAM_FLAG_ASYNC), q, 1);   // async: its buffer is only taken in the other stream's process
    pw_stream_connect(p.out, PW_DIRECTION_OUTPUT, PW_ID_ANY, pw_stream_flags(flags | PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_TRIGGER), q, 1);
    static const pw_registry_events re = [] { pw_registry_events e{}; e.version = PW_VERSION_REGISTRY_EVENTS; e.global = Impl::s_global; e.global_remove = Impl::s_remove; return e; }();
    p.registry = pw_core_get_registry(p.core, PW_VERSION_REGISTRY, 0);
    pw_registry_add_listener(p.registry, &p.on_registry, &re, &p);
    pw_thread_loop_unlock(p.loop);
}

AudioHold::~AudioHold() {
    auto& p = *p_;
    if (p.core) {
        follow(0);   // the player goes back to its own output before ours disappears
        pw_thread_loop_lock(p.loop);
        pw_core_sync(p.core, PW_ID_CORE, 0);
        pw_thread_loop_timed_wait(p.loop, 1);
        pw_stream_destroy(p.in); pw_stream_destroy(p.out);
        if (p.metadata) pw_proxy_destroy(reinterpret_cast<pw_proxy*>(p.metadata));
        pw_proxy_destroy(reinterpret_cast<pw_proxy*>(p.registry));
        pw_core_disconnect(p.core);
        pw_thread_loop_unlock(p.loop);
    }
    pw_thread_loop_stop(p.loop);
    if (p.context) pw_context_destroy(p.context);
    pw_thread_loop_destroy(p.loop);
}

void AudioHold::follow(int pid) {
    if (!p_->core || pid == p_->pid) return;
    pw_thread_loop_lock(p_->loop);
    p_->pid = pid;
    p_->sort();
    pw_thread_loop_unlock(p_->loop);
}
void AudioHold::aim(double s) { p_->line.aim(s); }
double AudioHold::now() const { return p_->line.now(); }
int AudioHold::streams() const {
    if (!p_->core) return 0;
    pw_thread_loop_lock(p_->loop);
    int n = 0;
    for (auto& [id, s] : p_->streams) n += s.held;
    pw_thread_loop_unlock(p_->loop);
    return n;
}

}  // namespace nrv
