#pragma once

#include "iq.hpp"

#include <string>
#include <vector>

namespace zdx {

std::vector<std::string> rtl_devices();
// Select by numeric index or exact USB serial. Use serial:<value> for numeric serials.
void receive_usb(const std::string& device, const RtlConfig& config, IqSink sink);

} // namespace zdx
