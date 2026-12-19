#pragma once
#include <condition_variable>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>

namespace zdx {
// The Cardputer's output level: the PipeWire default sink, in percent. It is
// system-wide and persists after exit. Desktop builds, or a device without
// wpctl, have none and keep ZeroDX's own gain.
class SystemVolume {
public:
    SystemVolume();
    ~SystemVolume();
    std::optional<int> level() const { return current; }
    // Applied on a worker; a newer request replaces one not yet applied.
    void set(int percent);
private:
    std::optional<int> current;
    std::mutex mutex;
    std::condition_variable_any wake;
    std::optional<int> pending;
    std::jthread worker; // last: stops before the state it uses
};
}
