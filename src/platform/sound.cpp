#include "sound.hpp"
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_ENGINE
#define MA_NO_GENERATION
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>
#include <stdexcept>

namespace zdx {
struct Sound::Impl {
    ma_device device{};
    Callback sink;
    bool initialized = false;
    ~Impl() { if (initialized) ma_device_uninit(&device); }
};
Sound::Sound(Callback sink) : impl(std::make_unique<Impl>()) {
    impl->sink = std::move(sink);
    auto config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_s16;
    config.playback.channels = 1;
    config.sampleRate = 12000;
    config.pUserData = impl.get();
    config.dataCallback = [](ma_device* device, void* out, const void*, ma_uint32 count) {
        static_cast<Impl*>(device->pUserData)->sink({static_cast<int16_t*>(out), count});
    };
    if (ma_device_init(nullptr, &config, &impl->device) != MA_SUCCESS)
        throw std::runtime_error("Audio device unavailable");
    impl->initialized = true;
    if (ma_device_get_context(&impl->device)->backend == ma_backend_null ||
        ma_device_start(&impl->device) != MA_SUCCESS) throw std::runtime_error("Cannot start speaker");
}
Sound::~Sound() = default;
}
