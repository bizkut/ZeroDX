#pragma once
#include "core/types.hpp"
#include <optional>
#include <string_view>

namespace zdx::hf {
// One complete, checked ACARS message.
struct AcarsMessage {
    std::string_view label;    // two characters, "_\x7f" for a general response
    std::string_view aircraft; // registration without leading dots
    std::string_view flight;   // downlinks with text only
    std::string_view number;   // downlink message number and block letter, "M01A"
    std::string_view text;     // after the message number and flight, line breaks kept
    char mode = 0, ack = 0, block = 0;
    bool down = true;
    std::optional<int> repaired{}; // wrong bits corrected, when the receiver counts them
    std::optional<int64_t> tick{}; // 12 kHz UTC clock, when known
};
// Labeled contents for the message page: what it is, who sent it, what its
// text says where the format is recognized, the text itself, then the link
// details. An empty value marks a heading.
std::vector<MessageField> acars_fields(const AcarsMessage&);
// libacars' text for the message as fields; no fields for "" or a failed CRC.
std::vector<MessageField> acars_app_fields(std::string_view decoded);
}
