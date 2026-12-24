# ZeroDX

Receive-only radio for the [M5Stack Cardputer Zero](https://docs.m5stack.com/): decode digital modes and listen to the
bands through public KiwiSDR and Airspy receivers, an RTL-SDR on USB, or your own rtl_tcp server, all from the keyboard.

ZeroDX never transmits.

<p>
<img src="store/screenshots/01-home.png" width="320" alt="Home">
<img src="store/screenshots/02-ft8.png" width="320" alt="FT8 decoding">
<img src="store/screenshots/03-modes.png" width="320" alt="Mode list">
</p>

## Features

- **Weak-signal modes:** FT8, FT4, JS8 (Normal, Slow, Fast, Turbo), CW and WSPR. **Enter** picks a receiver and the
  band most likely to be active at this time of day (best effort; the band may be quiet); a station journal, DX Hunter and a Multi view decode several modes at once on 20 m, 40 m or 30 m.
- **Data modes**, all from the Home mode list:
  - RTTY, PSK31/63/125, NAVTEX, SITOR-B, DSC and NCDXF beacons.
  - SSTV and WeatherFax pictures, saved as PNG.
  - APRS, VHF ACARS and HFDL (aircraft over HF, with the bundled dumphfdl).
    Enter on an ACARS message shows its contents by name: flight, aircraft, route, position, times and link details.
    Messages with one or two corrected bits are marked *Repaired*.
- **Listen:** AM, synchronous AM, USB, LSB, NFM and broadcast FM with RDS, on banks for broadcast, airband, marine, PMR446, 2 m/70 cm,
  NOAA weather, CB, LW/NDB and more, plus five memories.
  - Airport lookup tunes an airport's frequencies.
  - An NDB beacon identifier names the beacon you are hearing.
- **Scanners:** AM carriers on HF, FM broadcast stations with their RDS names, and channel activity (marine, PMR446,
  airband, …) that stops on a transmission and resumes after it, skipping channels that carry only noise.
- **Receivers:** public Airspy SpyServers and KiwiSDRs from their directories, filtered by country if you like
  (offline country map); local RTL-SDR dongles, rtl_tcp servers and your own KiwiSDR or SpyServer.
- **Radio Lab:** replay recordings and captures through every decoder, including AIS, RS41 radiosondes,
  POCSAG/FLEX, ADS-B and digital voice (DMR, D-STAR, M17, YSF).

Every decoder reports only messages that pass its checks (CRC, parity, FEC), and positions only when a message states
them. Thresholds and live results are documented in [PLAN.md](PLAN.md).

## Install

**From the Cardputer Zero App Store:** search for *ZeroDX*.

**Manually:** download `ZeroDX_<version>_rev1_arm64.deb` from the
[releases](https://github.com/bizkut/ZeroDX/releases) and install it on the Cardputer:

```bash
sudo apt install ./ZeroDX_0.20.25_rev1_arm64.deb
```

The app appears in the launcher. Settings and logs live in `~/.config/zerodx`.

## Using it

The softkey row at the bottom of every screen (keys **4**–**8**) shows what you can do; **H** shows help.

| On Home | |
| --- | --- |
| **Enter** | Search for activity in the selected mode (automatic band and receiver, best effort) |
| **4** Mode | Mode list: weak-signal, text, images, data links |
| **5** Band | Choose the band or service frequency |
| **6** Source | Receivers; **5** there filters public receivers by country |
| **7** Files | Recordings and Radio Lab |
| **L** | Listen: manual AM/SSB/FM receiver, **N** scans the current bank |
| **U** | Multi: several modes at once on 20 m, 40 m or 30 m |
| **J** / **Y** | Journal / DX Hunter |
| **K** | Stop |

While decoding, **A** switches to another mode (keeping the receiver when it can), **V** identifies the signal under
the cursor (FT8, FT4, JS8, CW, WSPR, RTTY, PSK31/63/125, NAVTEX, SITOR-B, DSC, SSTV and WeatherFax; move it with **F**/**X**, 50 Hz a step, or 10 Hz with the narrow filter **W**; in CW the decoder listens at the cursor), **N** tries the next receiver, **S** picks one, **L** locks it and **R** saves the last minute of audio.

### Your own receivers

Add them with **6 Source → 6 Add**, or in `~/.config/zerodx/receivers.json`:

```json
[
  {"source": "kiwi", "name": "Home Kiwi", "host": "kiwi.example.org", "port": 8073},
  {"source": "spy", "name": "Shack Airspy", "host": "192.168.1.20", "port": 5555},
  {"source": "rtl_tcp", "name": "Attic RTL", "host": "192.168.1.30", "port": 1234,
   "low": 24000000, "high": 1766000000, "rate": 240000}
]
```

An RTL-SDR dongle on the USB port is found automatically and receives from 24 MHz up. If it is off frequency, save its
serial number and correction in ppm (positive when signals appear too low):

```json
[{"source": "usb", "name": "RTL-SDR USB", "host": "serial:1090", "low": 24000000, "high": 1766000000, "ppm": 17}]
```

### HFDL

The package includes [dumphfdl](https://github.com/szpajder/dumphfdl) and libacars in `/usr/lib/zerodx`; nothing to
install. On the desktop simulator, put `dumphfdl` on the `PATH` (without it the mode list marks HFDL *needs dumphfdl*).

## Building

ZeroDX is C++20 with CMake. Dependencies are fetched at pinned commits.

**Desktop simulator** (macOS or Linux, SDL2):

```bash
cmake -B build
cmake --build build -j
ctest --test-dir build
./build/zerodx-app
```

**Cardputer package**, on native ARM64 Debian 13 (on the device, or an arm64 container):

```bash
cmake --preset cp0-native -B build-arm
cmake --build build-arm -j
cd build-arm && cpack
```

The `.deb` is written to `dist/`. Build dependencies: `libsdl2-dev` (desktop only), `libusb-1.0-0-dev`, `libpng-dev`,
`libcurl4-openssl-dev`, `libsqlite3-dev`, `libjson-c-dev`, `libsndfile1-dev`, `pkg-config`; for the bundled HFDL
helper also `libliquid-dev`, `libfftw3-dev`, `libglib2.0-dev`, `libconfig++-dev`, `libxml2-dev`, `libjansson-dev`,
`zlib1g-dev`.

## Responsible use

- Public KiwiSDRs and SpyServers are shared by their owners for free. ZeroDX uses one free channel at a time, follows
  each server's limits, and leaves full servers alone; please do the same.
- Listening rules differ by country. Some services (aviation, marine, pagers) may be received but not disclosed;
  ZeroDX keeps pager decoding to recordings only.
- Positions, schedules and aviation data are for interest only: **not for navigation or safety of life**.
- Listen names the likely station from the bundled [EiBi](http://www.eibispace.de/) shortwave schedule
  (*Likely: station [country], language*): a guess from frequency and UTC time, not an identification.

## License

ZeroDX is free software under the [GNU General Public License v3.0 or later](LICENSE). It bundles code under GPL,
LGPL, MIT, BSD and ISC licenses, and public-domain data; see [THIRD_PARTY.md](THIRD_PARTY.md).
