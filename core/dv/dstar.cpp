#include "dstar.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>

namespace zdx {
namespace {

// D-STAR header whitening sequence, reset at the first header bit.
constexpr auto kScrambler = [] {
    std::array<uint8_t, 660> bits{0, 0, 0, 0, 1, 1, 1};
    for (size_t i = 7; i < bits.size(); ++i) bits[i] = bits[i - 4] ^ bits[i - 7];
    return bits;
}();

// Raw discriminator sign patterns (1 = positive sample), chronological.
constexpr uint8_t kVoiceP[24] = {
    0,1,0,1,0,1,0,1,0,1,0,0,1,0,1,1,1,0,0,1,0,1,1,1};
constexpr uint8_t kVoiceInv[24] = {
    1,0,1,0,1,0,1,0,1,0,1,1,0,1,0,0,0,1,1,0,1,0,0,0};
constexpr uint8_t kHeaderP[24] = {
    1,0,1,0,1,0,1,0,1,0,0,0,1,0,0,1,1,0,1,0,1,1,1,1};
constexpr uint8_t kHeaderInv[24] = {
    0,1,0,1,0,1,0,1,0,1,1,1,0,1,1,0,0,1,0,1,0,0,0,0};

bool crcOk(const uint8_t* data, size_t size) {
    if (size < 2) return false;
    uint16_t crc = 0xffff;
    for (size_t n = 0; n + 2 < size; ++n) {
        for (int m = 0; m < 8; ++m) {
            crc ^= uint16_t((data[n] >> m) & 1u);
            crc = (crc & 1u) ? uint16_t((crc >> 1) ^ 0x8408u) : uint16_t(crc >> 1);
        }
    }
    crc ^= 0xffff;
    const uint16_t decoded = uint16_t((uint16_t(data[size - 1]) << 8) | data[size - 2]);
    return crc == decoded;
}

std::string textField(const uint8_t* p, size_t n) {
    std::string s;
    s.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        const unsigned char c = p[i];
        s.push_back(c >= 32 && c <= 126 ? char(c) : '.');
    }
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

std::array<uint8_t, 41> decodeHeader(const std::array<uint8_t, 660>& in) {
    std::array<uint8_t, 660> scr{}, deint{};
    for (int i = 0; i < 660; ++i) scr[i] = in[i] ^ kScrambler[i];

    int k = 0;
    for (int i = 0; i < 660; ++i) {
        deint[k] = scr[i];
        k += 24;
        if (k >= 672) k -= 671;
        else if (k >= 660) k -= 647;
    }

    static constexpr uint8_t branch[8] = {0, 3, 3, 0, 1, 2, 2, 1};
    static constexpr int pop4[4] = {0, 1, 1, 2};

    std::array<uint8_t, 330> tb0{}, tb1{}, tb2{}, tb3{};
    int pm[4] = {1000000, 1000000, 1000000, 1000000};
    pm[0] = 0;
    for (int n = 0; n < 330; ++n) {
        const uint8_t sym = uint8_t((deint[2 * n] & 1u) | ((deint[2 * n + 1] & 1u) << 1));
        int met[8];
        for (int j = 0; j < 8; ++j) met[j] = pop4[branch[j] ^ sym];
        int tmp[4];
        int m1 = met[0] + pm[0], m2 = met[2] + pm[1];
        if (m1 < m2) { tb0[n] = 0; tmp[0] = m1; } else { tb0[n] = 1; tmp[0] = m2; }
        m1 = met[4] + pm[2]; m2 = met[6] + pm[3];
        if (m1 < m2) { tb1[n] = 2; tmp[1] = m1; } else { tb1[n] = 3; tmp[1] = m2; }
        m1 = met[1] + pm[0]; m2 = met[3] + pm[1];
        if (m1 < m2) { tb2[n] = 0; tmp[2] = m1; } else { tb2[n] = 1; tmp[2] = m2; }
        m1 = met[5] + pm[2]; m2 = met[7] + pm[3];
        if (m1 < m2) { tb3[n] = 2; tmp[3] = m1; } else { tb3[n] = 3; tmp[3] = m2; }
        for (int j = 0; j < 4; ++j) pm[j] = tmp[j];
    }

    int state = 0;
    for (int s = 1; s < 4; ++s) if (pm[s] < pm[state]) state = s;
    std::array<uint8_t, 330> bits{};
    for (int n = 329; n >= 0; --n) {
        bits[n] = state >= 2 ? 1 : 0;
        switch (state) {
        case 0: state = tb0[n]; break;
        case 1: state = tb1[n]; break;
        case 2: state = tb2[n]; break;
        default: state = tb3[n]; break;
        }
    }

    std::array<uint8_t, 41> hdr{};
    for (int i = 0; i < 328; ++i)
        if (bits[i]) hdr[i / 8] |= uint8_t(1u << (i % 8));
    return hdr;
}

} // namespace

struct DStarReceiver::State {
    enum class Phase { Search, Header, HeaderVoice, Voice, Slow };
    enum class SlowType { None, Header, Text, Other };

    explicit State(Sink s) : sink(std::move(s)) {}

    Sink sink;
    DStarCall call;

    // Symbol timing recovery at 48 kS/s: 5-tap boxcar, DC tracker,
    // fractional interpolation and Gardner timing-error detector.
    std::array<float, 5> fir{};
    int firPos = 0;
    int firCount = 0;
    float dc = 0.0f;
    bool dcInit = false;
    float amp = 1.0f;
    std::array<float, 256> ring{};
    uint64_t filteredCount = 0;
    double nextT = 10.0;
    const double symbolPeriod = 10.0;
    bool havePrev = false;
    float prev = 0.0f;

    // Sync and framing state.
    std::array<uint8_t, 24> rawHist{};
    int histPos = 0;
    int histCount = 0;
    Phase phase = Phase::Search;
    bool inverted = false;
    // A single 24-bit sync with two errors is common enough in noise that
    // late entry must see a second sync exactly one 21-frame cycle later.
    static constexpr uint64_t cycle = 21 * 96;
    uint64_t symbol = 0;
    uint64_t expectedSync = 0;
    bool locked = false;

    std::array<uint8_t, 660> headerBits{};
    int headerPos = 0;

    std::array<uint8_t, 9> voiceBytes{};
    int voicePos = 0;
    int voiceFrame = 0;

    std::array<uint8_t, 3> slowBytes{};
    int slowPos = 0;

    // Header / slow-data metadata state.
    bool hdFields = false;
    std::array<uint8_t, 41> radioHeader{};
    int radioHeaderIndex = 0;
    SlowType slowType = SlowType::None;
    int slowCounter = 0;
    int textFrameIndex = 0;
    std::array<char, 20> text{};

    void resetSlow() {
        slowType = SlowType::None;
        slowCounter = 0;
        radioHeaderIndex = 0;
        textFrameIndex = 0;
        text.fill(' ');
        call.text.clear();
    }

    void resetCall() {
        call = {};
        locked = false;
        expectedSync = 0;
        hdFields = false;
        radioHeader.fill(0);
        radioHeaderIndex = 0;
        resetSlow();
    }

    void setFields(const uint8_t* hdr) {
        call.rpt2 = textField(hdr + 3, 8);
        call.rpt1 = textField(hdr + 11, 8);
        call.your = textField(hdr + 19, 8);
        const std::string my = textField(hdr + 27, 8);
        const std::string info = textField(hdr + 35, 4);
        call.my = info.empty() ? my : my + "/" + info;
    }

    float interpolate(double t) const {
        if (t < 0.0 || filteredCount < 2) return 0.0f;
        const uint64_t i = uint64_t(t);
        const double f = t - double(i);
        if (i + 1 >= filteredCount) return 0.0f;
        const float a = ring[i & 255u];
        const float b = ring[(i + 1) & 255u];
        return float(a + (b - a) * f);
    }

    int historyErrors(const uint8_t* pat) const {
        int e = 0;
        for (int i = 0; i < 24; ++i)
            if (rawHist[(histPos + i) % 24] != pat[i]) ++e;
        return e;
    }

    bool dataBit(bool rawPositive) const {
        return rawPositive == inverted;
    }

    void startVoiceFrame() {
        voicePos = 0;
        voiceBytes.fill(0);
    }

    void processSlowByte(uint8_t b) {
        if (slowType == SlowType::Header) {
            if (radioHeaderIndex < 41) radioHeader[radioHeaderIndex++] = b;
        } else if (slowType == SlowType::Text) {
            const int idx = 5 * textFrameIndex + 5 - slowCounter;
            if (idx >= 0 && idx < 20) text[idx] = (b >= 32 && b <= 126) ? char(b) : '.';
        }
    }

    void processSlow(bool firstFrame) {
        const uint8_t b0 = slowBytes[0], b1 = slowBytes[1], b2 = slowBytes[2];
        if (firstFrame || slowCounter == 0) {
            const int type = (b0 >> 4) & 0xf;
            slowCounter = b0 & 0xf;
            if (type > 6) {
                slowType = SlowType::None;
            } else if (type == 6) {
                slowType = SlowType::Other;
                slowCounter = 2;
            } else if (type == 4) {
                textFrameIndex = slowCounter % 4;
                slowCounter = 5;
                slowType = SlowType::Text;
            } else if (type == 5) {
                slowType = SlowType::Header;
            } else {
                slowType = SlowType::Other;
            }
            if (firstFrame) radioHeaderIndex = 0;
        } else if (slowCounter > 0) {
            processSlowByte(b0);
            --slowCounter;
        }
        if (slowCounter > 0) {
            processSlowByte(b1);
            --slowCounter;
        }
        if (slowCounter > 0) {
            processSlowByte(b2);
            --slowCounter;
        }
        if (slowType == SlowType::Header && radioHeaderIndex == 41) {
            if (!hdFields && crcOk(radioHeader.data(), radioHeader.size()))
                setFields(radioHeader.data());
            radioHeaderIndex = 0;
        }
        if (slowType == SlowType::Text) {
            std::string t(text.data(), text.size());
            while (!t.empty() && t.back() == ' ') t.pop_back();
            call.text = std::move(t);
        }
    }

    void finishVoiceFrame() {
        if (locked) sink(call, voiceBytes);
        startVoiceFrame();
        if (phase == Phase::HeaderVoice || ++voiceFrame >= 21) {
            phase = Phase::Search;
        } else {
            phase = Phase::Slow;
            slowPos = 0;
            slowBytes.fill(0);
        }
    }

    void onSymbol(float soft) {
        ++symbol;
        const bool raw = soft > 0.0f;
        rawHist[histPos] = raw ? 1u : 0u;
        histPos = (histPos + 1) % 24;
        if (histCount < 24) ++histCount;

        switch (phase) {
        case Phase::Search: {
            if (histCount < 24) return;
            if (expectedSync && symbol > expectedSync + 2) resetCall();
            const int evP = historyErrors(kVoiceP);
            const int evI = historyErrors(kVoiceInv);
            if (evP <= 2 || evI <= 2) {
                const bool inverse = evI < evP;
                if (expectedSync && (symbol + 2 < expectedSync || inverse != inverted))
                    return;
                if (expectedSync) locked = true;
                expectedSync = symbol + cycle;
                inverted = inverse;
                phase = Phase::Voice;
                voiceFrame = 0;
                startVoiceFrame();
                return;
            }
            // While awaiting the expected sync, don't mistake random speech
            // bits for a new header and lose the next 660 symbols.
            if (expectedSync) return;
            const int ehP = historyErrors(kHeaderP);
            const int ehI = historyErrors(kHeaderInv);
            if (ehP <= 2 || ehI <= 2) {
                resetCall();
                inverted = ehI < ehP;
                phase = Phase::Header;
                headerPos = 0;
            }
            return;
        }
        case Phase::Header: {
            headerBits[headerPos++] = dataBit(raw) ? 1u : 0u;
            if (headerPos == 660) {
                const auto hdr = decodeHeader(headerBits);
                if (crcOk(hdr.data(), hdr.size())) {
                    setFields(hdr.data());
                    hdFields = true;
                    locked = true;
                    // First voice carries sync instead of slow data.
                    expectedSync = symbol + 96;
                    phase = Phase::HeaderVoice;
                    startVoiceFrame();
                } else {
                    // A header with a bad CRC must not publish its metadata.
                    phase = Phase::Search;
                }
            }
            return;
        }
        case Phase::HeaderVoice:
        case Phase::Voice: {
            if (dataBit(raw)) voiceBytes[voicePos >> 3] |= uint8_t(1u << (voicePos & 7));
            if (++voicePos == 72) finishVoiceFrame();
            return;
        }
        case Phase::Slow: {
            if (dataBit(raw)) slowBytes[slowPos >> 3] |= uint8_t(1u << (slowPos & 7));
            if (++slowPos == 24) {
                if (slowBytes[0] || slowBytes[1] || slowBytes[2]) {
                    slowBytes[0] ^= 0x70;
                    slowBytes[1] ^= 0x4f;
                    slowBytes[2] ^= 0x93;
                    processSlow(voiceFrame == 1);
                }
                phase = Phase::Voice;
                startVoiceFrame();
            }
            return;
        }
        }
    }

    void pumpSymbols() {
        while (nextT + 1.0 < double(filteredCount)) {
            if (!havePrev) {
                prev = interpolate(nextT - symbolPeriod);
                havePrev = true;
            }
            const float cur = interpolate(nextT);
            const float mid = interpolate(nextT - 0.5 * symbolPeriod);
            const float norm = 4.0f * amp * amp + 1.0f;
            const float err = mid * (cur - prev) / norm;
            double dt = 0.1 * double(err) * symbolPeriod;
            dt = std::clamp(dt, -2.0, 2.0);
            nextT += symbolPeriod - dt;
            prev = cur;
            onSymbol(cur);
        }
    }

    void pushSample(int16_t s) {
        const float x = float(s);
        fir[firPos] = x;
        firPos = (firPos + 1) % 5;
        if (firCount < 5 && ++firCount < 5) return;
        float sum = 0.0f;
        for (float v : fir) sum += v;
        const float avg = sum * 0.2f;

        if (!dcInit) {
            dc = avg;
            dcInit = true;
        } else {
            dc += (avg - dc) * (1.0f / 2048.0f);
        }
        const float z = avg - dc;

        const float a = std::fabs(z);
        if (a > amp) amp += (a - amp) * 0.01f;
        else amp += (a - amp) * 0.0005f;
        if (amp < 1.0f) amp = 1.0f;

        ring[filteredCount & 255u] = z;
        ++filteredCount;
        pumpSymbols();
    }
};

DStarReceiver::DStarReceiver(Sink sink) : state_(std::make_unique<State>(std::move(sink))) {}
DStarReceiver::~DStarReceiver() = default;

void DStarReceiver::push(std::span<const int16_t> samples) {
    for (int16_t s : samples) state_->pushSample(s);
}

} // namespace zdx
