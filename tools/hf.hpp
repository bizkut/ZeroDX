#pragma once
namespace zdx {
inline constexpr auto hf_usage =
    "rtty|psk31|psk63|psk125|sstv|fax|beacon|navtex|sitor-b|marine-rtty|dsc|selcal|volmet INPUT.wav\n"
    "       [--tone Hz] [--reverse] [--us-tty] [--stop-bits 1|1.5] [--frequency-hz Hz] [--start-ms UTC_MS] [--images DIR] [--listen]\n"
    "    aprs|acars INPUT.wav (demodulated audio)\n"
    "    ais|rs41|pocsag|flex|dmr|dstar|m17|ysf FLAT_48K.wav|INPUT.dis [--slot 1|2] [--listen]\n"
    "    hfdl|vdl2 INPUT.jsonl (offline decoder export)\n"
    "    hfdl|vdl2|am|nfm|wfm|adsb|ism INPUT.cu8 --iq-rate SAMPLES_PER_SEC --frequency-hz CENTER_HZ\n"
    "       [--deemphasis 50|75] [--listen]\n"
    "    multi INPUT.cu8 --iq-rate SAMPLES_PER_SEC --frequency-hz CENTER_HZ --start-ms UTC_MS\n"
    "       [--channels ft8,js8,ft4,wspr] (default: ft8)";
// argv starts with the HF mode. No LVGL, USB or network. Audio only with --listen.
int hf_command(int argc, char** argv);
}
