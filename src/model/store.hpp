#pragma once

#include "core/discovery.hpp"
#include <memory>

namespace zdx {

// Use from the control thread. Times are UTC seconds except decode ticks,
// which retain the session's 12 kHz sample clock.
class Store {
public:
    explicit Store(const std::filesystem::path& db);
    ~Store();

    std::vector<HistoryEntry> history(int64_t now);
    void observe(const HistoryEntry& entry); // Live sessions only.
    void log(const Candidate& pair, Mode mode, int64_t tick, const Messages& messages);
    // Favorites use the key "favorite:" + receiver.id and the value "1" or "0".
    std::string get(const std::string& key, const std::string& fallback = "");
    void set(const std::string& key, const std::string& value);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace zdx
