#pragma once
#include "core/types.hpp"

namespace zdx {
Messages decode_ftx(Mode mode, std::span<const int16_t> pcm);
}
