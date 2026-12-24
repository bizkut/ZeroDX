#pragma once

#include "iq.hpp"

#include <string>
#include <vector>

namespace zdx {

std::vector<std::string> rtl_devices();
// Select by numeric index or exact USB serial. Use serial:<value> for numeric serials.
void receive_usb(const std::string& device, const RtlConfig& config, IqSink sink);

// While one exists on a thread, receive_usb there leaves the dongle open for the
// next call from any thread. Opening is slow, and an FC0013 froze after 45 to a
// few hundred openings. The outermost one closes the dongle when it ends.
class RtlKeepOpen {
public:
    RtlKeepOpen();
    ~RtlKeepOpen();
    RtlKeepOpen(const RtlKeepOpen&) = delete;
    RtlKeepOpen& operator=(const RtlKeepOpen&) = delete;
    // Releases an unused dongle to other applications.
    static void close();
};

} // namespace zdx
