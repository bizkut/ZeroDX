#include "core/cw/cw.hpp"

#include "core/types.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace zdx {
namespace {

constexpr int hop = sample_rate / 200; // 5 ms
constexpr int debounce = 3;
constexpr int max_run = 1000;
constexpr float min_unit = 4, max_unit = 50; // 60 to 4.8 WPM
constexpr float unit_step = 0.5f;
constexpr int unit_candidates = static_cast<int>((max_unit - min_unit) / unit_step) + 1;

constexpr auto morse_table = [] {
    std::array<char, 256> table{};
    const auto add = [&table](char ch, std::string_view code) {
        unsigned key = 1;
        for (char element : code) {
            key = 2 * key + (element == '-');
        }
        table[key] = ch;
    };
    constexpr std::string_view letters[] = {
        ".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..", ".---",
        "-.-", ".-..", "--", "-.", "---", ".--.", "--.-", ".-.", "...", "-",
        "..-", "...-", ".--", "-..-", "-.--", "--..",
    };
    constexpr std::string_view digits[] = {
        "-----", ".----", "..---", "...--", "....-", ".....", "-....", "--...",
        "---..", "----.",
    };
    for (unsigned i = 0; i < std::size(letters); ++i) {
        add(static_cast<char>('A' + i), letters[i]);
    }
    for (unsigned i = 0; i < std::size(digits); ++i) {
        add(static_cast<char>('0' + i), digits[i]);
    }
    add('.', ".-.-.-");
    add(',', "--..--");
    add('?', "..--..");
    add('\'', ".----.");
    add('!', "-.-.--");
    add('/', "-..-.");
    add('(', "-.--.");
    add(')', "-.--.-");
    add('&', ".-...");
    add(':', "---...");
    add(';', "-.-.-.");
    add('=', "-...-");
    add('+', ".-.-.");
    add('-', "-....-");
    add('_', "..--.-");
    add('"', ".-..-.");
    add('$', "...-..-");
    add('@', ".--.-.");
    return table;
}();

constexpr float square(float x) { return x * x; }

} // namespace

char morse_character(std::string_view elements) {
    if (elements.empty() || elements.size() > 7) return 0;
    unsigned key = 1;
    for (char element : elements) key = 2 * key + (element == '-');
    return morse_table[key];
}

CwDecoder::CwDecoder(int tone_hz, bool hide_e_t) : hide_e_t_(hide_e_t) {
    if (tone_hz <= 0 || tone_hz >= sample_rate / 2) {
        throw std::invalid_argument("CW pitch must be between 0 and 6000 Hz (exclusive)");
    }
    const double angle = 2.0 * std::numbers::pi * tone_hz / sample_rate;
    step_i_ = std::cos(angle);
    step_q_ = std::sin(angle);
}

std::string CwDecoder::push(std::span<const int16_t> pcm) {
    auto& s = state_;
    std::string text;
    for (const double sample : pcm) {
        s.current.i += sample * s.oscillator_i;
        s.current.q += sample * s.oscillator_q;
        s.current.power += sample * sample;
        const double next_i = s.oscillator_i * step_i_ - s.oscillator_q * step_q_;
        s.oscillator_q = s.oscillator_q * step_i_ + s.oscillator_i * step_q_;
        s.oscillator_i = next_i;
        if (++s.frame_samples == hop) {
            tick(text);
        }
    }
    return text;
}

std::string CwDecoder::finish() {
    std::string text;
    // Zero-pad the partial frame, then drain the tone filter and edge debounce.
    if (state_.frame_samples != 0) {
        tick(text);
    }
    for (int i = 0; i < 2 + debounce; ++i) {
        tick(text);
    }
    acquire_speed(true, text);
    emit_character(text);
    end_word(text);
    reset();
    return text;
}

void CwDecoder::reset() { state_ = {}; }

void CwDecoder::tick(std::string& text) {
    auto& s = state_;
    // Mix to baseband and correlate over three overlapping, weighted blocks.
    const double i = s.older.i + 2 * s.previous.i + s.current.i;
    const double q = s.older.q + 2 * s.previous.q + s.current.q;
    const double power = (s.older.power + 2 * s.previous.power + s.current.power) / (4 * hop);
    const double tone = (i * i + q * q) / (4 * hop * hop);
    s.older = s.previous;
    s.previous = s.current;
    s.current = {};
    s.frame_samples = 0;

    // Reject broadband noise and suppress small excursions when the tone is strong.
    s.peak_power = std::max(tone, 0.97 * s.peak_power);
    const bool detected = tone >= std::max({64.0, power * (s.keyed ? 0.12 : 0.20),
                                          s.peak_power * (s.keyed ? 0.12 : 0.18)});
    s.run_ticks = std::min(s.run_ticks + 1, max_run);
    if (detected == s.keyed) {
        s.edge_ticks = 0;
    } else if (++s.edge_ticks == debounce) {
        if (s.started) {
            complete_run({s.run_ticks - debounce, s.keyed}, text);
        }
        s.started = true;
        s.keyed = detected;
        s.run_ticks = debounce;
        s.edge_ticks = 0;
    }
    if (!s.keyed) {
        const int gap = s.run_ticks - s.edge_ticks;
        if (s.unit != 0) {
            extend_gap(gap, text);
        } else if (s.training_count != 0 &&
                   gap >= 8 * std::min(max_unit, static_cast<float>(s.longest_training_mark))) {
            acquire_speed(true, text);
            extend_gap(gap, text);
        }
    }
}

void CwDecoder::complete_run(Run run, std::string& text) {
    auto& s = state_;
    if (s.unit != 0) {
        decode_run(run, text);
        return;
    }
    // A leading gap (e.g. after discarding a carrier) says nothing about speed.
    if (s.training_count == 0 && !run.mark) {
        return;
    }
    if (run.mark && run.ticks >= 5 * max_unit) {
        s.training_count = 0;
        s.longest_training_mark = 0;
        return;
    }
    s.training[s.training_count++] = run;
    if (run.mark) {
        s.longest_training_mark = std::max(s.longest_training_mark, run.ticks);
    }
    if (s.training_count >= 3) {
        acquire_speed(s.training_count == s.training.size(), text);
    }
}

void CwDecoder::acquire_speed(bool force, std::string& text) {
    auto& s = state_;
    if (s.training_count == 0) {
        return;
    }
    std::array<float, unit_candidates> costs{};
    int best = 0;
    float best_cost = std::numeric_limits<float>::infinity();
    for (int i = 0; i < unit_candidates; ++i) {
        const float unit = min_unit + i * unit_step;
        for (std::size_t j = 0; j < s.training_count; ++j) {
            const auto [ticks, mark] = s.training[j];
            float error = std::min(std::abs(ticks - unit), std::abs(ticks - 3 * unit));
            if (!mark) {
                // Silence beyond a word separator is uninformative about speed.
                error = std::min(error, std::max(7 * unit - ticks, 0.0f));
            }
            costs[i] += square(error / std::max<float>(ticks, unit));
        }
        // A weak 20 WPM prior breaks ties when the received timing is ambiguous.
        const float cost = costs[i] + 0.005f * square(std::log2(unit / 12));
        if (cost < best_cost) {
            best = i;
            best_cost = cost;
        }
    }
    const float unit = min_unit + best * unit_step;
    if (!force) {
        for (int i = 0; i < unit_candidates; ++i) {
            const float other = min_unit + i * unit_step;
            if ((other < 0.72f * unit || other > 1.38f * unit) &&
                costs[i] < costs[best] + 0.035f * s.training_count) {
                // Sparse evidence can fit two very different speeds (e.g. E E and T T).
                return;
            }
        }
    }
    s.unit = unit;
    for (std::size_t i = 0; i < s.training_count; ++i) {
        decode_run(s.training[i], text);
    }
    s.training_count = 0;
}

void CwDecoder::decode_run(Run run, std::string& text) {
    auto& s = state_;
    const float ticks = static_cast<float>(run.ticks);
    const int units = ticks < 2 * s.unit ? 1 : 3;
    if (run.mark) {
        if (s.symbol >= morse_table.size() / 2 || ticks >= 5 * s.unit) {
            s.symbol = 0;
        } else if (s.symbol != 0) {
            s.symbol = 2 * s.symbol + (units == 3);
        }
    } else {
        extend_gap(run.ticks, text);
    }
    if (run.mark || ticks < 5 * s.unit) {
        const float correction = ticks / units - s.unit;
        if (std::abs(correction) <= 0.35f * s.unit) {
            s.unit = std::clamp(s.unit + 0.08f * correction, min_unit, max_unit);
        }
    }
}

void CwDecoder::extend_gap(int ticks, std::string& text) {
    auto& s = state_;
    if (ticks >= 2 * s.unit && s.symbol != 1) {
        emit_character(text);
    }
    if (ticks >= 5 * s.unit && !s.word_gap && (!s.held.empty() || s.word_open)) {
        end_word(text);
        s.word_gap = true;
    }
}

void CwDecoder::emit_character(std::string& text) {
    auto& s = state_;
    if (const char ch = morse_table[s.symbol]) {
        s.word_gap = false;
        if (s.word_open) {
            text += ch;
        } else {
            s.held += ch;
            if (!hide_e_t_ || (ch != 'E' && ch != 'T')) {
                if (s.wrote_character) text += ' ';
                text += s.held;
                s.held.clear();
                s.word_open = s.wrote_character = true;
            }
        }
    }
    s.symbol = 1;
}

void CwDecoder::end_word(std::string& text) {
    auto& s = state_;
    s.held.clear(); // only E and T: not written
    s.word_open = false;
}

} // namespace zdx
