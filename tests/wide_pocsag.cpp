#include "core/wide/wide.hpp"
#include <algorithm>
#include <bit>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace {
using namespace zdx::hf;
using Bits = std::vector<uint8_t>;
using Pcm = std::vector<int16_t>;
using Batch = std::array<uint32_t, 16>;
constexpr uint32_t sync = 0x7cd215d8, idle = 0x7a89c197;
constexpr int64_t startTick = 50721;

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

// Independent systematic encoder: feedback register with the generator's
// implicit leading term omitted. Verify against the published codewords.
constexpr uint32_t encode(uint32_t data) {
    uint32_t check = 0;
    for (int bit = 20; bit >= 0; --bit) {
        const auto feedback = ((check >> 9) ^ (data >> bit)) & 1;
        check = ((check << 1) & 1023) ^ (feedback ? 0x369u : 0u);
    }
    const uint32_t word = (data << 11) | (check << 1);
    return word | (std::popcount(word) & 1u);
}
static_assert(encode(idle >> 11) == idle && encode(sync >> 11) == sync);

uint32_t address(unsigned capcode, unsigned function) {
    return encode((capcode / 8) * 4 + function);
}

std::vector<uint32_t> messages(std::span<const uint8_t> chars, int width) {
    Bits bits;
    for (auto c : chars)
        for (int i = 0; i < width; ++i) bits.push_back((c >> i) & 1);
    const size_t characterCount = bits.size();
    bits.resize((bits.size() + 19) / 20 * 20);
    if (width == 4) {
        for (size_t i = characterCount; i < bits.size(); i += 4) {
            bits[i + 2] = 1;
            bits[i + 3] = 1;
        }
    }
    std::vector<uint32_t> words;
    for (size_t i = 0; i < bits.size();) {
        uint32_t payload = 1;
        for (int n = 0; n < 20; ++n) payload = (payload << 1) | bits[i++];
        words.push_back(encode(payload));
    }
    return words;
}

std::vector<uint32_t> alpha(std::string_view text) {
    const auto* bytes = reinterpret_cast<const uint8_t*>(text.data());
    return messages({bytes, text.size()}, 7);
}

void put(Bits& bits, uint32_t word) {
    for (int bit = 31; bit >= 0; --bit) bits.push_back((word >> bit) & 1);
}

void preamble(Bits& bits, bool noisy = false) {
    for (int i = 0; i < 576; ++i) bits.push_back((i & 1) ^ (noisy && (i == 331 || i == 565)));
}

void put(Bits& bits, const Batch& batch, uint32_t marker = sync) {
    put(bits, marker);
    for (uint32_t word : batch) put(bits, word);
}

Batch emptyBatch() {
    Batch out;
    out.fill(idle);
    return out;
}

struct Pages {
    Batch first = emptyBatch(), second = emptyBatch();
};

Pages pages() {
    Pages x;
    x.first[14] = address(123455, 3);
    auto letters = alpha("PAGER TEST 42\x03");
    x.first[15] = letters.front();
    std::copy(letters.begin() + 1, letters.end(), x.second.begin());
    x.second[9] = address(654324, 0);
    constexpr uint8_t number[] = {11, 15, 9, 4, 0, 14, 13, 1, 2};
    auto digits = messages(number, 4);
    std::copy(digits.begin(), digits.end(), x.second.begin() + 10);
    x.second[12] = address(111118, 2); // address terminates numeric, idle terminates tone-only
    return x;
}

Bits wire(const Pages& p, bool noisy = false, uint32_t sync1 = sync, uint32_t sync2 = sync) {
    Bits bits;
    preamble(bits, noisy);
    put(bits, p.first, sync1);
    put(bits, p.second, sync2);
    return bits;
}

uint32_t rand(uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return state;
}

// Add an off-center two-level discriminator with a finite rise time, clock
// offset, drift in the DC offset, additive noise and sparse impulse noise.
Pcm waveform(const Bits& bits, int baud, bool invert = false, int ppm = 0, int noise = 0) {
    uint32_t rng = 753153;
    Pcm samples;
    constexpr int lead = 213;
    for (int n = 0; n < lead; ++n) samples.push_back(int(rand(rng) % 601) - 300);
    constexpr int64_t period = 48000LL * 1000000;
    const int64_t step = int64_t(baud) * (1000000 + ppm);
    samples.reserve(lead + (bits.size() * period + step - 1) / step);
    int level = 0;
    for (int64_t phase = 0; size_t(phase / period) < bits.size(); phase += step) {
        const auto i = size_t(phase / period);
        const int target = (bool(bits[i]) != invert) ? 6100 : -4900;
        level += (target - level) / 3;
        const int floor = 6700 - int(i % 421) * 3;
        const int fuzz = int(rand(rng) % unsigned(2 * noise + 1)) - noise;
        const int impulse = noise && samples.size() % 227 == 25 ? -5300 : 0;
        samples.push_back(int16_t(floor + level + fuzz + impulse));
    }
    return samples;
}

void feed(Decoder& decoder, std::span<const int16_t> samples, int64_t tick) {
    size_t block = 1;
    while (!samples.empty()) {
        const size_t n = std::min(samples.size(), block);
        decoder.push(tick, samples.first(n));
        tick += int64_t(n);
        samples = samples.subspan(n);
        block = (block * 43 + 9) % 361 + 1;
    }
}

Sink capture(std::vector<Report>& reports) {
    Sink sink;
    sink.report = [&](Report report) { reports.push_back(std::move(report)); };
    return sink;
}

std::vector<Report> run(std::span<const int16_t> samples) {
    std::vector<Report> reports;
    auto decoder = pocsag(Config{Kind::Pocsag}, capture(reports));
    feed(*decoder, samples, startTick);
    decoder->finish();
    return reports;
}

void check(std::span<const Report> reports, int baud, std::span<const std::string_view> expected) {
    require(reports.size() == expected.size(), "unexpected report count at " + std::to_string(baud) +
        ": " + std::to_string(reports.size()));
    int64_t last = 0;
    const auto prefix = std::to_string(baud) + " bps ";
    for (size_t i = 0; i < reports.size(); ++i) {
        const auto& report = reports[i];
        require(report.text == prefix + std::string(expected[i]), report.text);
        require(report.protocol == "POCSAG" && !report.position, "wrong report metadata");
        require(report.tick > last, "reports not in address order");
        last = report.tick;
    }
}

constexpr std::string_view expected[] = {
    "capcode 123455 function 3: PAGER TEST 42",
    "capcode 654324 function 0: U[940]-12",
    "capcode 111118 function 2 (tone only)"
};

void writeFixture(const char* path, std::span<const int16_t> samples) {
    std::ofstream out(path, std::ios::binary);
    for (uint16_t sample : samples) {
        out.put(char(sample & 255));
        out.put(char(sample >> 8));
    }
    out.close();
    require(bool(out), "could not write discriminator fixture");
}
} // namespace

int main(int argc, char** argv) {
    auto corrected = pages();
    corrected.first[14] ^= (1u << 28) | 1u; // protect address and parity together
    corrected.first[15] ^= 1u << 24;
    corrected.second[4] ^= (1u << 31) | (1u << 12); // corrected idle must terminate the page
    corrected.second[12] ^= (1u << 18) | (1u << 22); // corrected address closes numeric with next idle
    const auto good = wire(corrected, true, sync ^ (1u << 5) ^ (1u << 19), sync ^ (1u << 30));
    Pcm fixture;
    for (int baud : {512, 1200, 2400}) {
        const bool inverted = baud == 1200;
        const int ppm = inverted ? -8700 : 12300;
        const auto samples = waveform(good, baud, inverted, ppm, 2500);
        const auto reports = run(samples);
        check(reports, baud, expected);
        const int64_t ideal = (startTick + 213 + (576 + 15 * 32) * 48000LL * 1000000 /
                               (int64_t(baud) * (1000000 + ppm))) / 4;
        require(reports.front().tick >= ideal - 2 && reports.front().tick < ideal + 25,
                "address timestamp must use the 12 kHz clock");
        fixture.insert(fixture.end(), samples.begin(), samples.end());
        fixture.resize(fixture.size() + 4376);
    }
    const auto combined = run(fixture);
    require(combined.size() == 9, "failed to reacquire across baud changes");
    for (size_t i = 0; i < 3; ++i)
        check(std::span(combined).subspan(i * 3, 3), std::array{512, 1200, 2400}[i], expected);

    for (int kind = 0; kind < 3; ++kind) {
        auto broken = pages();
        // Triple errors cannot decode to any codeword within radius two.
        if (kind == 0) broken.first[14] ^= 0x800202u;
        if (kind == 1) broken.second[0] ^= 0x800202u;
        if (kind == 2) broken.second[4] ^= 0x800202u;
        check(run(waveform(wire(broken), 2400)), 2400, std::span(expected).subspan(1));
    }
    require(run(waveform(wire(pages(), false, sync, sync ^ 0x800202u), 1200)).empty(),
            "broken batch sync leaked a cross-batch or misaligned report");

    auto cut = wire(pages());
    cut.resize(576 + 544 + 32 + 4 * 32 + 16); // halfway into first terminating idle
    auto shortAudio = waveform(cut, 1200);
    require(run(shortAudio).empty(), "EOF leaked unterminated payload");
    shortAudio.resize(shortAudio.size() + 6500);
    require(run(shortAudio).empty(), "squelch tail acted as a valid terminator");
    cut.resize(576 + 544 + 32 + 4 * 32); // complete payload followed only by ringing/silence
    shortAudio = waveform(cut, 1200, true);
    shortAudio.resize(shortAudio.size() + 6500, 6700);
    require(run(shortAudio).empty(), "DC tail acted as a valid terminator");

    Bits late;
    for (int i = 0; i < 12; ++i) put(late, idle); // recording begins inside the previous batch
    put(late, pages().first);
    put(late, pages().second);
    check(run(waveform(late, 1200)), 1200, std::span(expected).subspan(1));
    Bits lone;
    put(lone, pages().second);
    require(run(waveform(lone, 1200)).empty(), "single sync without preamble released data");

    auto malformed = emptyBatch();
    malformed[0] = address(1024, 3);
    malformed[1] = alpha("A").front(); // includes complete NUL before text resumes
    malformed[2] = alpha("BBB")[0];
    malformed[4] = address(1034, 3);
    malformed[5] = encode((alpha("AB").front() >> 11) | 1); // non-padding partial IA5
    malformed[6] = address(1043, 1);
    malformed[7] = alpha("??").front(); // unsupported function with payload
    malformed[8] = address(1052, 0);
    constexpr uint8_t spare[] = {1, 10, 2};
    malformed[9] = messages(spare, 4).front();
    malformed[10] = address(1061, 3);
    malformed[11] = alpha("\x1bX").front(); // binary/control bytes are not clear text
    Bits invalid;
    preamble(invalid);
    put(invalid, malformed);
    require(run(waveform(invalid, 2400)).empty(), "malformed or unsupported data released");

    Bits longPage;
    preamble(longPage);
    auto full = emptyBatch();
    full[0] = address(1024, 3);
    const auto longText = alpha(std::string(1025, 'R'));
    size_t word = 0;
    for (int slot = 1; word < longText.size(); slot = 0) {
        while (slot < 16 && word < longText.size()) full[size_t(slot++)] = longText[word++];
        put(longPage, full);
        full = emptyBatch();
    }
    put(longPage, full);
    require(run(waveform(longPage, 2400)).empty(), "oversized page was truncated and reported");

    uint32_t rng = 147;
    Pcm noise(96000);
    for (auto& sample : noise) sample = int16_t(int(rand(rng) % 9001) - 4000);
    require(run(noise).empty(), "noise produced a false page");

    std::vector<Report> reports;
    auto decoder = pocsag(Config{Kind::Pocsag}, capture(reports));
    const auto clean = waveform(wire(pages()), 1200);
    const auto split = size_t(213 + (576 + 544 - 8) * 40);
    feed(*decoder, std::span(clean).first(split), startTick);
    feed(*decoder, std::span(clean).subspan(split), startTick + int64_t(split) + 700);
    decoder->finish();
    require(reports.empty(), "decoder bridged a timestamp discontinuity");

    if (argc > 1) writeFixture(argv[1], fixture);
}
