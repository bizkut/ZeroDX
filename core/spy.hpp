#pragma once

#include "iq.hpp"

#include <functional>
#include <string>

namespace zdx {
// A restricted server's live IQ center range, as its sync message reports it
// (public directory listings can be stale). Called before the requested
// center is checked against it.
using SpyWindow = std::function<void(uint32_t min_center, uint32_t max_center)>;
void receive_spy(const std::string& host, int port, uint32_t center_hz, IqSink sink,
                 int min_rate = 12000, bool exclusive = false, const SpyWindow& window = {});
}
