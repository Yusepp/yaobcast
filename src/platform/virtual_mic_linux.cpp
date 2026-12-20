#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#include <algorithm>
#include <stdexcept>

#include "platform/virtual_mic.hpp"
#include "raii.hpp"

namespace {

struct PipeWire {
    PipeWire() { pw_init(nullptr, nullptr); }
    PipeWire(const PipeWire&) = delete;
    PipeWire& operator=(const PipeWire&) = delete;
    ~PipeWire() { pw_deinit(); }
};

}  // namespace

struct VirtualMic::Impl {
    AudioRing ring;
    std::atomic<bool> lost{false};
    // Each of these needs the one before.
    PipeWire library;
    Owned<pw_thread_loop, pw_thread_loop_destroy> loop;
    Owned<pw_stream, pw_stream_destroy> stream;

    Impl();
    ~Impl() {
        if (loop) pw_thread_loop_stop(loop.get());  // nothing may call process() from here on
    }

    // PipeWire calls this on its own thread when another program wants sound.
    static void process(void* user) {
        auto& self = *static_cast<Impl*>(user);
        pw_buffer* const buffer = pw_stream_dequeue_buffer(self.stream.get());
        if (!buffer) return;
        spa_data& out = buffer->buffer->datas[0];
        if (out.data) {
            size_t n = out.maxsize / sizeof(float);
            if (buffer->requested) n = std::min<size_t>(n, buffer->requested);
            self.ring.read(static_cast<float*>(out.data), n);
            out.chunk->offset = 0;
            out.chunk->stride = sizeof(float);
            out.chunk->size = uint32_t(n * sizeof(float));
        }
        pw_stream_queue_buffer(self.stream.get(), buffer);
    }

    static void state_changed(void* user, pw_stream_state, pw_stream_state now, const char*) {
        if (now == PW_STREAM_STATE_ERROR || now == PW_STREAM_STATE_UNCONNECTED)
            static_cast<Impl*>(user)->lost = true;
    }

    static constexpr pw_stream_events kEvents = [] {
        pw_stream_events e{};
        e.version = PW_VERSION_STREAM_EVENTS;
        e.state_changed = state_changed;
        e.process = process;
        return e;
    }();
};

VirtualMic::Impl::Impl() {
    auto check = [](bool ok) {
        if (!ok)
            throw std::runtime_error("Cannot create the virtual microphone. Is PipeWire running?");
    };
    loop.reset(pw_thread_loop_new("yaobcast-mic", nullptr));
    check(loop != nullptr);

    // Other programs list an "Audio/Source" as a microphone. The stream owns the properties.
    pw_properties* const properties =
        pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CLASS, "Audio/Source",
                          PW_KEY_NODE_NAME, "yaobcast-mic", PW_KEY_NODE_DESCRIPTION, public_name(),
                          PW_KEY_NODE_VIRTUAL, "true", PW_KEY_NODE_LATENCY, "512/48000", nullptr);
    stream.reset(pw_stream_new_simple(pw_thread_loop_get_loop(loop.get()), public_name(),
                                      properties, &kEvents, this));
    check(stream != nullptr);

    // Offer one format: mono, 48 kHz, float.
    uint8_t space[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(space, sizeof space);
    spa_audio_info_raw info{};
    info.format = SPA_AUDIO_FORMAT_F32;
    info.rate = kRate;
    info.channels = 1;
    info.position[0] = SPA_AUDIO_CHANNEL_MONO;
    const spa_pod* formats[] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info)};
    const auto flags = pw_stream_flags(PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS);
    check(pw_stream_connect(stream.get(), PW_DIRECTION_OUTPUT, PW_ID_ANY, flags, formats, 1) >= 0);
    check(pw_thread_loop_start(loop.get()) >= 0);
}

VirtualMic::VirtualMic() : impl_(std::make_unique<Impl>()) {}
VirtualMic::~VirtualMic() = default;

const char* VirtualMic::public_name() {
    return "Yaobcast Microphone";
}

void VirtualMic::write(const float* samples, size_t n) {
    impl_->ring.write(samples, n);
}

void VirtualMic::check() const {
    if (impl_->lost) throw std::runtime_error("The connection to PipeWire was lost.");
}
