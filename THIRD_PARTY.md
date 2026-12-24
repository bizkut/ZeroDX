# Third-party software and data

ZeroDX is distributed under the GNU General Public License v3.0 or later (see `LICENSE`). The Cardputer package
contains or links the components below, each under its own license; all are compatible with GPL-3.0-or-later.
Sources are fetched at the pinned commits listed in the CMake files. The package installs each license text in
`/usr/share/doc/zerodx/licenses/`.

## Linked into the `zerodx` program

| Component | Use | License |
| --- | --- | --- |
| [LVGL](https://github.com/lvgl/lvgl) | user interface | MIT |
| [miniaudio](https://github.com/mackron/miniaudio) | audio output | public domain (Unlicense) or MIT-0 |
| [ft8_lib](https://github.com/kgoba/ft8_lib) | FT8/FT4 | MIT |
| [gfsk8-modem-clean](https://github.com/jfrancis42/gfsk8-modem-clean) | JS8 | GPL-3.0 |
| [rtlsdr-wsprd](https://github.com/Guenael/rtlsdr-wsprd) | WSPR decoder | GPL-3.0 |
| [FFTW 3.3.10](https://www.fftw.org/) | WSPR decoder FFT | GPL-2.0-or-later |
| [libsamplerate](https://github.com/libsndfile/libsamplerate) | resampling | BSD-2-Clause |
| [osmocom rtl-sdr](https://gitea.osmocom.org/sdr/rtl-sdr) | RTL-SDR USB driver | GPL-2.0-or-later |
| [DSDcc](https://github.com/f4exb/dsdcc) (FEC only) | DMR, D-STAR | GPL-3.0 |
| [mbelib-neo](https://github.com/arancormonk/mbelib-neo) | AMBE voice | GPL-2.0-or-later |
| [libm17](https://github.com/M17-Project/libm17) | M17 | GPL-2.0-or-later |
| [codec2](https://github.com/drowe67/codec2) | M17 voice | LGPL-2.1 |
| [kiss_fft](https://github.com/mborgerding/kissfft) (via ft8_lib) | spectra | BSD-3-Clause |

mbelib-neo also contains TETRA ACELP codebook data under ETSI terms (`LicenseRef-ETSI-EN-300-395-2-data`). ZeroDX
does not decode TETRA; that object is not linked into the program.

## Bundled helper programs (`/usr/lib/zerodx`)

| Component | Use | License |
| --- | --- | --- |
| [dumphfdl 1.7.0](https://github.com/szpajder/dumphfdl) | HFDL decoding | GPL-3.0 |
| [libacars 2.2.3](https://github.com/szpajder/libacars) | ACARS/ADS-C/CPDLC in HFDL and on the ACARS message page | MIT |
| [liquid-dsp 1.7.0](https://github.com/jgaeddert/liquid-dsp) (Debian `libliquid1`) | DSP for dumphfdl | MIT |
| [libfec](https://github.com/quiet/libfec) (Debian `libfec0`) | FEC for liquid-dsp | LGPL-2.1 |

dumphfdl and libacars are built unchanged from the tagged releases named above; liquid-dsp and libfec are the
unmodified Debian 13 binaries, whose source is in the Debian archive.

## Data

| File | Source | License |
| --- | --- | --- |
| `airband.tsv` | [OurAirports](https://ourairports.com/data/) airports and frequencies | public domain |
| `ndb.tsv` | OurAirports navaids | public domain |
| `eibi.tsv` | [EiBi](http://www.eibispace.de/) shortwave schedule by Eike Bierwirth, converted by `tools/eibi_data.py` | free to copy and distribute, also within third-party software (EiBi README, section A) |
| `countries.bin` | [Natural Earth](https://www.naturalearthdata.com/) 1:50m admin-0 countries, version 5.2.0-pre, commit ca96624a | public domain |

At run time ZeroDX downloads the public receiver lists of [Airspy](https://airspy.com/directory/) and
[KiwiSDR](http://kiwisdr.com/public/) (through rx.skywavelinux.com or rx.linkfanel.net); they are not bundled.
