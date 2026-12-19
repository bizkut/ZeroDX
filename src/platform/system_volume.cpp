#include "system_volume.hpp"
#include <algorithm>
#if !USE_DESKTOP
#include <cmath>
#include <cstdio>
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

namespace zdx {
#if !USE_DESKTOP
namespace {
std::optional<int> read_level() {
    FILE* pipe = popen("wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null", "r");
    if (!pipe) return {};
    double value = -1;
    const int fields = std::fscanf(pipe, "Volume: %lf", &value);
    pclose(pipe);
    if (fields != 1 || value < 0) return {};
    return std::clamp(int(std::lround(value * 100)), 0, 100);
}
void write_level(int percent) {
    char value[8];
    std::snprintf(value, sizeof value, "%d%%", percent);
    char* argv[]{const_cast<char*>("wpctl"), const_cast<char*>("set-volume"),
                 const_cast<char*>("@DEFAULT_AUDIO_SINK@"), value, nullptr};
    pid_t pid;
    if (posix_spawnp(&pid, "wpctl", nullptr, nullptr, argv, environ) == 0) waitpid(pid, nullptr, 0);
}
}
#endif

SystemVolume::SystemVolume() {
#if !USE_DESKTOP
    current = read_level();
    if (!current) return;
    worker = std::jthread([this](std::stop_token stop) {
        std::unique_lock lock(mutex);
        while (wake.wait(lock, stop, [&] { return pending.has_value(); })) {
            const int percent = *pending;
            pending.reset();
            lock.unlock();
            write_level(percent);
            lock.lock();
        }
    });
#endif
}
SystemVolume::~SystemVolume() = default;

void SystemVolume::set(int percent) {
    if (!current) return;
    current = std::clamp(percent, 0, 100);
    { std::lock_guard guard(mutex); pending = current; }
    wake.notify_one();
}
}
