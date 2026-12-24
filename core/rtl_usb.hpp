#pragma once

#include "iq.hpp"

#include <memory>
#include <string>
#include <vector>

namespace zdx {

std::vector<std::string> rtl_devices();
// Select by numeric index or exact USB serial. Use serial:<value> for numeric serials.
void receive_usb(const std::string& device, const RtlConfig& config, IqSink sink);

// An open, configured dongle that can be retuned between captures. Opening is
// slow, and an FC0013 froze after 45 to a few hundred openings.
class RtlUsb {
public:
    RtlUsb(const std::string& device, const RtlConfig& config);
    ~RtlUsb();
    // Tunes and streams until the sink returns false.
    void receive(uint32_t center_hz, IqSink sink);
private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace zdx
