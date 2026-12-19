#pragma once

#include "iq.hpp"
#include <string>

namespace zdx {
void receive_rtl_tcp(const std::string& host, int port, const RtlConfig& config,
                     IqSink sink, unsigned reconnects = 1);
}
