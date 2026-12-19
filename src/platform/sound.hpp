#pragma once
#include <functional>
#include <memory>
#include <span>
#include <cstdint>

namespace zdx {
class Sound {
public:
    using Callback = std::function<void(std::span<int16_t>)>;
    explicit Sound(Callback sink);
    ~Sound();
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
