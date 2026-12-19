#pragma once

#include "iq.hpp"

#include <string>

namespace zdx {
void receive_spy(const std::string& host, int port, uint32_t center_hz, IqSink sink,
                 int min_rate = 12000, bool exclusive = false);
}
