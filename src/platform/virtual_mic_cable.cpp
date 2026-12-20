// On Windows and macOS a normal program cannot create a microphone. VB-CABLE is a driver with a
// loudspeaker whose sound comes out of a microphone.
#include <algorithm>
#include <stdexcept>

#include "platform/virtual_mic.hpp"
#include "sdl.hpp"

namespace {

#ifdef __APPLE__
constexpr const char *kSpeaker = "VB-Cable", *kMicrophone = "VB-Cable";
#else
constexpr const char *kSpeaker = "CABLE Input", *kMicrophone = "CABLE Output";
#endif

SDL_AudioDeviceID find_speaker() {
    for (const SDL_AudioDeviceID id : sdl_list(SDL_GetAudioPlaybackDevices)) {
        const char* name = SDL_GetAudioDeviceName(id);
        if (name && std::string(name).find(kSpeaker) != std::string::npos) return id;
    }
    throw std::runtime_error(
        "This needs the free VB-CABLE driver (vb-audio.com/Cable). Install it, then restart "
        "Yaobcast.");
}

}  // namespace

struct VirtualMic::Impl {
    AudioRing ring;
    std::vector<float> block;
    Owned<SDL_AudioStream, SDL_DestroyAudioStream> stream;  // last member: it uses the others

    Impl() {
        const SDL_AudioSpec spec{SDL_AUDIO_F32, 1, kRate};
        stream.reset(SDL_OpenAudioDeviceStream(find_speaker(), &spec, pull, this));
        if (!stream || !SDL_ResumeAudioStreamDevice(stream.get()))
            throw_sdl_error("Cannot open VB-CABLE: ");
    }

    // SDL calls this on its own thread when the loudspeaker needs sound.
    static void SDLCALL pull(void* user, SDL_AudioStream* stream, int needed, int) {
        auto& [ring, block, _] = *static_cast<Impl*>(user);
        block.resize(size_t(std::max(needed, 0)) / sizeof(float));
        ring.read(block.data(), block.size());
        SDL_PutAudioStreamData(stream, block.data(), int(block.size() * sizeof(float)));
    }
};

VirtualMic::VirtualMic() : impl_(std::make_unique<Impl>()) {}
VirtualMic::~VirtualMic() = default;

const char* VirtualMic::public_name() {
    return kMicrophone;
}
void VirtualMic::write(const float* samples, size_t n) {
    impl_->ring.write(samples, n);
}
void VirtualMic::check() const {}
