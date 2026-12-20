#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace zdx {

// ".-" -> 'A'; 0 when the elements are not a known character.
char morse_character(std::string_view elements);

class CwDecoder {
public:
    // hide_e_t: hold a word while it has only E and T (single dots and
    // dashes), write it from its first other letter and drop words of only E
    // and T. For live listening, where those are mostly blips from
    // neighbouring signals 30-60 Hz away or fading; genuine ones ("EE"
    // sign-offs) are rare. Off for beacon IDs such as TT or ET.
    explicit CwDecoder(int tone_hz = 700, bool hide_e_t = false);

    // Consume mono 12 kHz PCM and return newly decoded text (no trailing spaces).
    std::string push(std::span<const int16_t> pcm);
    // Flush the last character and reset for a new stream at the same pitch.
    std::string finish();
    void reset();

private:
    struct Frame {
        double i = 0, q = 0, power = 0;
    };

    struct Run {
        int ticks;
        bool mark;
    };

    struct State {
        Frame current, previous, older;
        double oscillator_i = 1, oscillator_q = 0;
        double peak_power = 0;
        int frame_samples = 0;
        int run_ticks = 0, edge_ticks = 0;
        bool keyed = false, started = false;

        std::array<Run, 24> training{};
        std::size_t training_count = 0;
        int longest_training_mark = 0;
        float unit = 0;
        unsigned symbol = 1;
        bool wrote_character = false, word_gap = false;
        std::string held;       // current word so far while it has only E and T
        bool word_open = false; // current word already being written
    };

    void tick(std::string& text);
    void complete_run(Run run, std::string& text);
    void acquire_speed(bool force, std::string& text);
    void decode_run(Run run, std::string& text);
    void extend_gap(int ticks, std::string& text);
    void emit_character(std::string& text);
    void end_word(std::string& text);

    double step_i_, step_q_;
    bool hide_e_t_;
    State state_;
};

} // namespace zdx
