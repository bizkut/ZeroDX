#include "recording.hpp"

#include <sndfile.h>
#include <charconv>
#include <chrono>
#include <cmath>
#include <ctime>
#include <fcntl.h>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <system_error>
#include <unistd.h>

namespace zdx {
namespace {
constexpr std::string_view tag = "ZeroDX UTC_ms=";

// Never replace a recording. Remove only files created in this transaction
// if an export fails (including the second half of a SigMF pair).
struct NewFile {
    std::filesystem::path path;
    int fd;
    bool keep = false;
    explicit NewFile(std::filesystem::path p) : path(std::move(p)),
        fd(::open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600)) {
        if (fd < 0) throw std::system_error(errno, std::generic_category(), path.string());
    }
    NewFile(const NewFile&) = delete;
    ~NewFile() {
        if (fd >= 0) ::close(fd);
        if (!keep) ::unlink(path.c_str());
    }
    void write(std::span<const std::byte> bytes) {
        while (!bytes.empty()) {
            auto n = ::write(fd, bytes.data(), bytes.size());
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw std::system_error(errno, std::generic_category(), path.string());
            bytes = bytes.subspan(n);
        }
    }
    void close() {
        int result = ::close(fd);
        fd = -1;
        if (result) throw std::system_error(errno, std::generic_category(), path.string());
    }
};

std::string utc(int64_t tick) {
    using namespace std::chrono;
    using Ticks = duration<int64_t, std::ratio<1, sample_rate>>;
    const sys_time<Ticks> t{Ticks{tick}};
    auto whole = floor<seconds>(t);
    auto time = system_clock::to_time_t(whole);
    std::tm tm{};
    if (!gmtime_r(&time, &tm)) throw std::runtime_error("invalid capture UTC");
    std::ostringstream out;
    out << std::put_time(&tm, "%FT%T") << '.' << std::setw(9) << std::setfill('0')
        << round<nanoseconds>(t - whole).count() << 'Z';
    return out.str();
}
} // namespace

void write_audio(const std::filesystem::path& path, const RecordingInfo& info,
                 int64_t tick, std::span<const int16_t> pcm) {
    if (pcm.empty()) throw std::runtime_error("no audio to save");
    NewFile output(path);
    SF_INFO format{};
    format.channels = 1;
    format.samplerate = sample_rate;
    format.format = SF_FORMAT_WAV | SF_FORMAT_PCM_16;
    std::unique_ptr<SNDFILE, decltype(&sf_close)> file(sf_open_fd(output.fd, SFM_WRITE, &format, SF_FALSE), sf_close);
    if (!file) throw std::runtime_error(sf_strerror(nullptr));
    auto comment = std::string(tag) + std::to_string(tick / 12) + " tick=" + std::to_string(tick) +
                   (info.estimated ? " estimated " : " replay ") + info.source +
                   (info.audio_cut ? " RF_Hz=" : " USB_Hz=") + std::to_string(info.frequency) + " " + info.mode;
    if (info.audio_cut) comment+=" cut="+std::to_string(info.audio_cut);
    const auto n = static_cast<sf_count_t>(pcm.size());
    if (sf_set_string(file.get(), SF_STR_COMMENT, comment.c_str()) || sf_writef_short(file.get(), pcm.data(), n) != n)
        throw std::runtime_error("cannot write " + path.string());
    if (sf_close(file.release())) throw std::runtime_error("cannot finish " + path.string());
    output.close();
    output.keep = true;
}

int64_t recording_start(std::string_view comment) {
    if (!comment.starts_with(tag)) return 0;
    comment.remove_prefix(tag.size());
    auto parse = [](std::string_view field) {
        int64_t n;
        auto end = field.data() + field.substr(0, field.find(' ')).size();
        auto [ptr, ec] = std::from_chars(field.data(), end, n);
        if (ec != std::errc{} || ptr != end || n < 0 || n > 253402300799999LL * 12)
            throw std::runtime_error("invalid ZeroDX capture timestamp");
        return n;
    };
    auto ms = parse(comment);
    if (ms > 253402300799999LL) throw std::runtime_error("capture timestamp out of range");
    auto split = comment.find(' ');
    if (split == comment.npos || !comment.substr(split).starts_with(" tick=")) return ms * 12;
    auto tick = parse(comment.substr(split + 6));
    if (tick / 12 != ms) throw std::runtime_error("inconsistent capture timestamp");
    return tick;
}

void IqHistory::push(uint32_t seq, double rate, int64_t tick, std::span<const IQ> samples) {
    if (!history_ || rate_ != rate) {
        if (!std::isfinite(rate) || rate < 10000 || rate > 3072000 || seconds_ < 1)
            throw std::invalid_argument("invalid IQ history settings");
        const auto capacity = static_cast<size_t>(std::ceil(rate * seconds_));
        std::cerr << "IQ history: " << capacity * sizeof(Cu8) << " bytes (cu8)\n";
        if (capacity > (32u << 20)) throw std::runtime_error("IQ history exceeds 64 MiB; reduce --iq-seconds");
        rate_ = rate;
        next_.reset();
        history_ = std::make_unique<History<Cu8>>(capacity);
    }
    if (next_ != seq) {
        history_->reset();
        tick_ = tick;
    }
    next_ = seq + 1u;
    std::array<Cu8, 4096> buffer;
    auto quantize = [](float x) { return static_cast<uint8_t>(std::clamp(128.f + x * 128.f, 0.f, 255.f)); };
    while (!samples.empty()) {
        auto n = std::min(samples.size(), buffer.size());
        for (size_t i = 0; i < n; ++i) buffer[i] = {quantize(samples[i].real()), quantize(samples[i].imag())};
        history_->push({buffer.data(), n});
        samples = samples.subspan(n);
    }
}

IqSnapshot IqHistory::snapshot() const {
    if (!history_ || !history_->size()) throw std::runtime_error("no IQ to save");
    return {tick_ + std::llround(history_->begin() * double(sample_rate) / rate_), rate_, history_->snapshot()};
}

void IqSnapshot::save(const std::filesystem::path& prefix, const RecordingInfo& info) const {
    std::ostringstream json;
    json << std::setprecision(17) << "{\n  \"global\": {\"core:version\": \"1.2.5\", \"core:datatype\": \"cu8\", "
         << "\"core:sample_rate\": " << rate << ", \"core:recorder\": \"ZeroDX\", \"core:description\": "
         << std::quoted(info.mode + " " + info.source + (info.estimated ? " (estimated UTC)" : " (replay)"))
         << "},\n  \"captures\": [{\"core:sample_start\": 0, \"core:frequency\": " << info.frequency
         << ", \"core:datetime\": \"" << utc(tick) << "\"}],\n  \"annotations\": []\n}\n";
    auto text = json.str();
    NewFile samples(prefix.string() + ".sigmf-data");
    NewFile meta(prefix.string() + ".sigmf-meta");
    samples.write(std::as_bytes(std::span(data)));
    samples.close();
    meta.write(std::as_bytes(std::span(text)));
    meta.close();
    samples.keep = meta.keep = true;
}
} // namespace zdx
