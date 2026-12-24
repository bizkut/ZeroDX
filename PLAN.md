# ZeroDX — Cardputer Zero HF receiver

**Status: Phase 16 — every digital mode selectable on Home (4 Mode); Listen scanners for FM broadcast stations with RDS names and for channel activity; public KiwiSDRs alongside Airspy, with a country filter.** Receive-only. Use **L Listen** for AM, sideband and FM audio and **N** to scan a bank, **U Multi** for simultaneous 20 m decoding or **Enter** for activity search in the selected mode. Discovery is best effort: an available receiver does not guarantee a transmission. Physical HF USB and sustained hardware-backed rtl_tcp acceptance remain open.

### Using ZeroDX

The bottom strip aligns with the physical **4–8** keys. On Home, **4** cycles modes, **5** cycles bands, **6** opens sources, **7** files and **8** settings. Each screen shows its own actions. In input fields the number row types digits. Tap **Esc** for Back, or hold **Esc for three seconds** to exit. Release early to cancel the exit.

For the version, platform and supported receivers, press **8 Setup → 4 Prev → 7 Open** from Home. This opens **App information**. Press **8** or **Esc** to return to Settings.

To delete a recording, open **7 Files**, select it with **4/5**, press **6 Delete** (or Del/Backspace), then **7 Delete** to confirm. Any other key cancels. **Enter** opens a recording. Stop a replay with **K** before deleting its file.

Launch **ZeroDX** on Cardputer or `zerodx-app` in the desktop build. It opens muted without connecting to a receiver. Use **F/X** for mode, **Z/C** for band and **Enter** to search. **S** opens sources; **U** refreshes, **V** favorites, **Enter** locks a receiver and **A** restores automatic selection. Use **O** to set source policy or manual host type, then **S → E** to enter a host. Airspy refreshes automatically while browsing; Kiwi uses direct or saved hosts, not a scraped directory. KiwiSDR proxy addresses (`<id>.proxy.kiwisdr.com`) work: ZeroDX follows the proxy's redirect to `<id>.proxy2.kiwisdr.com` and the same receiver ID, at most 3 hops. Any other redirect is refused with its target shown, so the Kiwi password only goes to the host you entered or its own proxy; add the target yourself if you trust it. Encrypted (https) Kiwi addresses are not supported.

During reception use **Space** to switch between waterfall and messages, **N** for the next eligible pair, **L** for receiver lock, **D** for dial Hz and **Z/C** for 100 Hz steps. **M** toggles sound, **W** narrows the listening filter to ±180 Hz around the cursor and makes cursor steps 10 Hz instead of 50 Hz, **F/X** moves the cursor or selects a message. The waterfall shows the cursor's audio Hz and, on a USB dial, the RF frequency it marks. **R** saves up to 60 seconds of audio; **P** replays WAV files. **G** plots grids. **T** switches theme, **H** shows help, **Esc** goes back, **K** stops and **Q** exits.

The default folder is `$XDG_CONFIG_HOME/zerodx` or `~/.config/zerodx`. It contains `radio.db`, `recordings/`, the manual host and the optional `receivers.json` array. Use `--config DIR` for a separate profile, `--offline` for USB and files only, `--no-directory` to restrict network reception to saved hosts, `--no-usb` to skip enumeration and `--mode ft4 --replay FILE.wav` for untagged audio. ZeroDX recordings carry their original timing, mode and dial. A saved HF upconverter profile, for example:

```json
[
  {"source":"rtl_tcp","name":"Shack","host":"192.168.1.20","port":1234,
   "low":1000000,"high":30000000,"rate":240000,"offset":125000000,"ppm":0}
]
```

Use the actual hardware range and offset in Hz. For USB use `"source":"usb"` and `"host":"serial:YOUR_SERIAL"`. For direct sampling replace `offset` with `direct` (1 for I, 2 for Q); for verified native HF specify `hf_verified:true` instead. Optional fields include `gain_tenths`, `lat`, `lon`, `favorite`, `region` and `enabled`. Other source types: `kiwi`, `kiwi-iq`, `spy`. Do not store passwords in profiles.

## Product decisions

- Support four live sources: **KiwiSDR**, **Airspy SpyServer**, **RTL-SDR USB** and **rtl_tcp**. All share the same tuning, decoding, recording and logging features. Compare weak-signal performance using recordings and live reception.
- Start from the Cardputer Zero C++/LVGL template with its 320×170 keyboard UI, SDL desktop simulator, MVVM bindings and ARM64 Debian packaging. Use [ZeroWave](https://github.com/bizkut/ZeroWave) for its color theme and spectrum/waterfall styling only. Design ZeroDX's screens and controls around reception tasks rather than adopting ZeroWave's tabs, mode grid or scanner shortcuts.
- Focus on HF, including 160–10 m amateur presets and shortwave broadcast listening. Allow lower frequencies where the receiver supports them. No assumption that an advertised tuning range implies a suitable antenna.
- First prove **FT8, FT4 and JS8 reception**. Extra modes below are candidates, not promised compatibility. Proposed license: GPLv3; check each dependency, redistribution terms and required notices before importing code or shipping binaries.

## Architecture: one reception engine, multiple clients

Build `zerodx-core` as a portable C++ library with no LVGL, SDL or Cardputer dependencies. The first deliverable is a working KiwiSDR decoder, not a framework. Extract interfaces as the live and replay paths need them.

- `core/receivers` exposes capabilities, tune, start and stop for live receivers and replay. A stream carries typed audio or complex IQ blocks with sample rate, sample index, RF reference, timing confidence, discontinuity flags and a session ID. Never require an audio-only source to synthesize IQ.
- `core/dsp` owns filtering, frequency translation, decimation, demodulation, resampling and spectrum generation. `core/audio` handles listening separately. Keep the original IQ available when required by the selected decoder.
- `core/decoders` declares each mode's input format, bandwidth, timing and window requirements. Emit common reception events with source, time, frequency, mode and quality plus typed payloads for text, station reports, positions or images. Drop stale events after a source change.
- `core/selection`, `core/recording` and `core/database` own ranking, capture and persistence. `src/` retains the template's application, platform, model, view model and view boundaries. The UI consumes snapshots and events, never raw network callbacks.
- `tools/` hosts headless receiver and decoder CLIs and benchmarks. `tests/` holds licensed fixtures and DSP, transport and decoder regressions. Track dependency origins in `third_party/`; keep device packaging separate from the portable library.

## What the operator sees

### Visual direction

Use the [reference palette](https://github.com/bizkut/ZeroWave/blob/HEAD/zerowave.py) as the starting point for the dark theme: near-black `#07080E`, cyan `#48CEFF` for focus and tuning, green `#38E684` for confirmed reception and sparse pink `#FF4C9E` accents. Define shared LVGL theme roles, with contrasting equivalents for the light theme. Use text as well as color to distinguish searching, streaming, confirmed reception and replay.

Keep a common tuning strip with mode, frequency and a short source or search status. Give the rest of the screen to the current task:

- **Finding activity:** show the band and receiver being tried, time to the next complete decode window and actions to skip, cancel or tune manually. Keep receiver lists out of the normal path.
- **Listening and tuning:** give the spectrum and scrolling waterfall most of the display. Use a dark noise floor, blue-to-cyan signal traces, bright peaks and a separate tuning cursor with passband edges. Mark gaps and clear history on retune so old signals cannot be mistaken for current activity.
- **Reading digital signals:** give FT8/FT4 rows and slot timing priority. Keep a shallow waterfall aligned with audio offsets; expand it on demand without losing the selected message. For JS8, show assembled conversation text rather than a table of individual frames.
- **Viewing images, maps or logs:** let the image, map or history use the main area without a permanent waterfall. Returning to live reception restores the current tuning and decoder state.

### Views and controls

| View | Main actions and information |
| --- | --- |
| Radio | Direct frequency entry, band presets, tuning steps, spectrum and waterfall, signal meter, passband, AGC, volume, mute, memories and recording. Start with USB, LSB, AM and CW; add SAM and NFM where supported. |
| Decode | Mode preset selects frequency, demodulation, passband and decoder. Show UTC, slot progress, SNR, audio offset, decoded text and grid when available. Filter CQ calls, follow a callsign or read assembled JS8 conversations. |
| Receiver | Show the device or endpoint, antenna location, stream health and selection reason. AUTO, NEXT, LOCK and manual selection; favorites, recent receivers, region and source filters. |
| Map | Plot decoded grids and paths from the **receiving antenna**. Allow a grid per USB device or network profile. Mark estimated positions and omit distances if either endpoint is unknown. |
| Log | Search reception history, filter by band/mode/receiver, replay recordings through the same decoders, review unique stations and longest paths. These are reception reports, not completed QSOs. |
| Settings | Enabled sources, directory refresh, private receivers, RTL device and server profiles, audio, storage limits and optional alerts. No automatic uploads of spots, recordings or location. |

Keep frequent actions one key away. Show contextual actions rather than fixed page tabs: band, mode and filter while tuning; CQ filtering, station details and follow while decoding. Keep Esc for back. Choose the remaining key assignments after trying discovery, tuning and decoding on the physical keyboard. Changing views, opening receiver details or muting must not stop decoding.

## Receiver discovery and profiles

**Airspy:** read the [live JSON feed](https://airspy.com/directory/status.json) used by the [receiver directory](https://airspy.com/directory/). Show **Available only**: `online && registered && currentClientCount < maxClients`. Use `streamingHost` and `streamingPort`; retain advertised frequencies, current center, bandwidth, control permissions, antenna, location and session limit. Refresh on open, every 30 seconds while browsing, and on manual request. Recheck stale availability before connecting.

**KiwiSDR:** use the [official public receiver directory](http://kiwisdr.com/public/) as the discovery reference. It presents a “Click to show KiwiSDRs” prompt, not a direct JSON feed. Confirm a supported machine-readable source and permitted refresh interval before enabling automatic directory refresh. Do not automate the interactive gate or apply Airspy's polling interval to KiwiSDR. Allow direct entry of public and private hosts and automatic selection from saved hosts even without directory access. Confirm available public slots, authentication and stream capabilities at connection time. Keep credentials out of logs and directory caches.

Normalize both listings without discarding source-specific restrictions. Preserve selection by stable server identity rather than row number. Keep the last good list and show its age on refresh failure; never represent cached availability as live. If no eligible server remains, explain why and offer refresh, changing filters or manual entry. A directory update must not interrupt an active session.

**RTL-SDR USB:** enumerate attached dongles with [librtlsdr](https://github.com/osmocom/rtl-sdr) at startup, on device changes and on manual refresh. Identify devices by unique serial where possible, not enumeration order. If serials collide, ask the operator to distinguish the devices before applying a saved profile. Show busy, permission denied and disconnected states separately. Never force another application or driver off the device.

**rtl_tcp:** add named endpoints by hostname or IP and port (default `1234`). Include enabled profiles in AUTO and allow direct selection without a directory. Use a trusted LAN or VPN: standard [rtl_tcp](https://github.com/osmocom/rtl-sdr/blob/master/src/rtl_tcp.c) has no built-in encryption or authentication. Do not scan the network for servers.

**RTL tuning profiles:** store usable RF range, sample rate, automatic or manual gain, PPM correction, antenna location and HF path per receiver. Support native tuning with a compatible driver, direct sampling on supported hardware, or an external upconverter with a configured offset. Only expose controls supported by the selected path. Do not assume every dongle covers HF or that a remote tuner ID proves it. For an upconverter, apply the offset once at the tuner boundary; display, log and replay the original RF frequency. Keep unknown or incompatible HF paths out of AUTO until configured or verified.

## Activity-first reception

Band and receiver selection are independent. Default to **AUTO / AUTO** when the operator selects a mode without a preset.

| Band | Receiver | Search scope |
| --- | --- | --- |
| AUTO | AUTO | Rank eligible receiver–band pairs across enabled sources. |
| Fixed | AUTO | Try receivers only on the selected band. An explicit dial frequency stays fixed. |
| AUTO | LOCK | Retune only the selected receiver within its permitted range. |
| Fixed | LOCK | Monitor that combination without hopping, even when quiet. |

### Candidate selection

Apply a source policy before ranking: **Automatic** (default), **Prefer local** (try eligible USB first), **Local only** (USB, no network), or **Remote only** (network sources). LOCK pins one receiver regardless of rank. If an explicit policy change excludes a locked source, require unlocking before switching.

Maintain a capability record per receiver: usable RF ranges, sample rates, instantaneous bandwidth, IQ/audio formats, demodulation options, tuning rights, antenna, location and observed health. Distinguish configured, advertised and measured values. Resolve each activity preset to a dial frequency, passband, demodulator and decoder requirements before searching. For example, 20 m FT8 uses 14.074 MHz upper sideband; 20 m SSTV uses 14.230 MHz upper sideband with an image decoder. Offer a reason when no source qualifies.

1. **Filter.** Combine enabled local devices, saved endpoints and directory entries. Never block local reception on directory refresh. In USB-only mode skip all network requests and never fail over to a server. Exclude unavailable, blocked, unauthorized and cooling-down receivers. Require the entire requested RF passband, a compatible stream format and enough sample bandwidth. A shared, fixed-center SpyServer is usable only if the target fits its accessible window. Check access and tuning at connection time; distinguish requested settings from confirmed ones.
2. **Rank pairs, not servers alone.** Prefer recent valid decodes and unique stations per observed minute for this receiver, band, mode and UTC window, then stream reliability. Use antenna suitability, capacity and latency as tie-breakers. Give new receivers a fair chance. Use daylight at the receiving antenna rather than the user's location as a propagation hint. Apply a geographic preference only when requested.
3. **Connect one at a time.** Don't occupy multiple public slots to benchmark them. Respect session limits. If busy, denied or unable to tune, release the device or connection and try the next eligible candidate with bounded attempts and a per-receiver cooldown.
4. **Measure.** Record complete observation time, sample gaps, clipping, timing drift and disconnects. Compare digital modes by valid decodes and unique callsigns per complete observation window, not raw totals. For listening, use signal-to-noise and stream continuity rather than loudness. Do not display a calibrated-looking quality score without supporting measurements.
5. **Stay put after confirmation.** Do not continually chase a higher-ranked pair. Before considering a quality-driven switch, observe at least four complete FT8 periods or eight FT4 periods. Silence alone is not evidence of receiver failure. Avoid switching mid-message or mid-image. Retry short interruptions, then fail over on persistent loss within the permitted scope. Never combine samples across receivers or retunes.
6. **Keep operator control.** NEXT skips to the next permitted pair; reuse the connection when retuning the same receiver. Disable NEXT when both settings are fixed. LOCK permits reconnecting only to the same receiver. Manual selection bypasses ranking, not access restrictions.

Store local SQLite history by receiver, band, mode and time window. Favor recent evidence and retain sample counts. Each decode should carry UTC, receiver identity and known coordinates, dial frequency, mode, audio offset, decoded payload and available quality measurements. Separate replay results from live statistics.

### FT8 discovery and confirmation

- **Cold start:** try 20 m (14.074 MHz) first in daylight at the receiver, 40 m (7.074 MHz) first at night. If location is unknown, start with 20 m. Try the other band next if eligible. Recent evidence can override this order. Include other supported presets such as 30 m (10.136 MHz), 17 m (18.100 MHz), 15 m (21.074 MHz), 12 m (24.915 MHz) and 10 m (28.074 MHz). Apply the regional band plan and source limits first.
- **Optional hints:** subject to access policies and rate limits, use fresh regional activity from [PSK Reporter](https://pskreporter.info/) for supported digital modes, [WSPRnet](https://www.wsprnet.org/) for WSPR and [Reverse Beacon Network](https://www.reversebeacon.net/) for CW. [NOAA space weather](https://www.swpc.noaa.gov/) is context, not proof of activity. Cache with timestamps, ignore stale or unavailable data and never block discovery on these services. Local only makes no external requests.
- **Show progress:** display mode, attempt number, band, frequency, receiver and countdown. Distinguish *available*, *streaming*, *signal detected* and *decode confirmed*. A short spectrum observation during capture may suggest activity; neither peaks nor third-party reports count as a decode. Do not reject weak signals solely because peaks are absent.
- **Confirm locally:** discard the partial slot after tuning. Collect a complete UTC-aligned 15-second FT8 window from the settled stream. On the first valid local FT8 message, open the decoder view with that message. Otherwise try a second complete window. A gap invalidates a window; it does not count as silence. Clear confirmation and stale decoder results on every retune or reconnect.
- **Bound the search:** initial FT8 defaults are three distinct pairs or 180 seconds total, whichever comes first, including connection and settling time. Do not start a trial that cannot fit one full slot. Skip busy or failed connections promptly. An unconfirmed pair is not a failed receiver. Stop on success, cancellation or exhaustion; never loop indefinitely. Offer Cancel, Next and Manual during discovery.
- **Report the outcome:** distinguish no compatible receiver, no working stream and no confirmed FT8 activity within the budget. If a stream is usable, offer to keep listening without claiming activity. Otherwise offer retry or manual selection. Release unused sessions. A fixed band plus locked receiver stays tuned rather than starting another search.

### Other mode strategies

| Mode | Evidence and dwell policy |
| --- | --- |
| FT4 | Use FT4 presets and complete 7.5-second UTC slots. Confirm with a valid FT4 message. |
| JS8 | Monitor calling frequencies over multiple complete submode periods. Allow extended waiting for intermittent conversations. |
| WSPR | Allow a whole aligned two-minute cycle plus alignment time. Use a longer search budget than FT8. |
| CW / RTTY | Look for keyed tones or characteristic shifts in the relevant segments. Show tentative detection separately from readable text. |
| SSTV | Wait for image headers on calling frequencies; stay tuned during image acquisition. |
| WeatherFax / NAVTEX / shortwave | Rank scheduled stations by UTC and coverage. Allow waiting for the next broadcast; schedule matches are not live confirmation. |
| HFDL | Try known ground-station frequencies and confirm with valid frames. |

Use mode-specific time limits and offer explicit monitoring for intermittent services. Unlike DX Hunter, normal discovery stops searching when it succeeds.

## Signal path

- **KiwiSDR:** use [KiwiClient](https://github.com/jks-prv/kiwiclient) as the protocol reference. Start with uncompressed USB audio; compare with IQ plus local sideband demodulation. Use receiver waterfall and signal data when available. Evaluate GNSS timing on IQ streams when valid.
- **SpyServer:** negotiate TCP capabilities, tuning rights, IQ format and decimation. Request the narrowest usable stream, demodulate locally and use server FFT data where available. See [spyserver_client](https://github.com/miweber67/spyserver_client) for a reference implementation.
- **RTL-SDR USB:** use librtlsdr/libusb directly, without a local server. Own the handle for one session, apply supported profile settings, clear stale samples and receive asynchronously into bounded buffers. On cancellation or unplug, stop capture and join the worker before closing the handle.
- **rtl_tcp:** implement a TCP client, not a server. Read the complete 12-byte `RTL0` header including tuner type and gain count. Send standard five-byte control messages (command byte and big-endian 32-bit value). Handle fragmented reads, preserve split IQ pairs, time out stalled streams and reapply settings on reconnect. Standard commands have no tuning acknowledgement; discard buffered pre-retune data and mark unsettled windows invalid.
- **Common RTL pipeline:** convert interleaved unsigned 8-bit I/Q from either transport to the same complex sample format. Generate the spectrum locally, channel-filter before decimation, then feed the selected demodulator or IQ decoder. Budget two bytes per complex sample before transport overhead; local decimation cannot reduce network traffic already sent by rtl_tcp. Select a supported source rate the link and device can sustain. Neither transport supplies UTC sample timestamps.
- **Shared processing:** preserve IQ for decoders that require it. For weak-signal audio decoders, normalize to 12 kHz mono PCM. Keep sample-rate conversion and filters separate from speaker effects. Fork playback, recording and decoding before volume, mute, squelch and noise reduction.
- **Timing:** use bounded buffers and sample counts, not packet arrival times, to maintain the timeline. Track sequence gaps, sample-rate error and UTC alignment. Where capture timestamps are unavailable, estimate and expose timing uncertainty. FT8 uses 15 s periods, FT4 7.5 s; JS8 uses submode-specific windows. Reset on retune or source change, mark incomplete windows and resynchronize. Do not silently compress gaps.
- **Runtime:** network I/O, DSP, decoding, recording and database work stay off the LVGL thread. Bound queues and recording storage, expose overruns, cancel stale connections and release public slots on exit. Record source metadata with WAV files so replay reproduces timing and tuning.

## Recording, replay and performance

Keep a bounded 60-second pre-roll buffer by default for decoded-channel audio (1.44 MB at 12 kHz mono PCM16). Allow rewind and saving a recent transmission without interrupting live decoding. Make IQ buffering opt-in and show its memory cost before enabling it (30.72 MB for 60 seconds at 256 kS/s with 8-bit I and Q). Export WAV audio with metadata or SigMF IQ. Replay may change decoder; retuning and re-filtering are limited to the captured bandwidth. Keep live and replay timelines separate.

Provisional device targets, not measured results:

| Metric | Target |
| --- | --- |
| UI / waterfall while visible | 20–30 / 10–20 frames per second |
| CPU share of total device capacity | Idle <10%, listening <40%, sustained decoding <80% |
| Typical application resident memory | Below 120 MB; report optional IQ buffers separately |
| Steady-state playback and decoding | No audio underruns, unbounded queues or accumulating slot backlog |

Measure on ARM64 with repeatable recordings and live streams. Report rates, active modes, memory, temperature, dropped samples and worst decode time. Reuse buffers and FFT plans; optimize with NEON only where profiling warrants it. Reduce waterfall work before sacrificing capture or decoding continuity.

## Implementation order and acceptance

### 0. Prepare reproducible tests

- Establish a desktop recording/replay harness. Collect known-answer recordings for each mode and noise-only controls. Test late packets, missing samples, clock offsets, retunes and reconnects.
- Record provenance, license, expected messages and timestamps. Require identical results when replaying the same samples with different input block sizes.

Desktop fixtures: `ctest --test-dir build --output-on-failure` includes loopback Kiwi WebSocket replay using the pinned ft8_lib recording `191111_110115.wav` and its companion transcript (11:01:15 UTC, GJ0KYZ RK9AX MO05). The synthetic FT4 sample uses the upstream generator; JS8 Normal has an independent WO7I tone vector and a generated multi-frame test. None of these alone demonstrates live reception.

For independent audio checks, configure with `-DZDX_RECORDINGS=/absolute/path/to/recordings` and FFmpeg installed. `tests/external_audio.py` checks hashes, converts to mono PCM16 and pads only the trailing partial slot with silence. The time origin is relative, not a measured UTC. Keep these inputs local; both source repositories declare GPLv3, but recording redistribution rights have not been independently verified.

- `ft4.wav`: [WSJT-X sample](https://raw.githubusercontent.com/WSJTX/wsjtx/967c85a6119110788b0df3782cf796485b2cee14/samples/FT4/000000_000002.wav), 6.048 s padded to 7.5 s. Compare decoded text and frequency against the 18 messages from WSJT-X 2.6.1 `jt9 -5 -w 0 -d 3 -L 50 -H 3200`. Report misses explicitly. For the FT8 fixture the same command with `-8` yields one reference message at 1234 Hz.
- `js8.mp3`: [SigIDWiki sample mirrored by radiom](https://raw.githubusercontent.com/thepacket/radiom/a6c95ca5c6b8f7f6104920145cd74705c3fa45e4/audio/js8/js8_sigidwiki.mp3), padded to nine 15 s periods. Check each primary-channel payload and type against JS8Call 2.2.0 `js8 -8 -w 0 -d 3` on those same slots. Its CLI returns encoded frames, not formatted conversation text. Compare the assembled body with the embedded comment; preserve the extra leading colon and trailing `D3N` rather than assuming they are display text or a valid checksum.

### 1. Prove KiwiSDR reception first

- **First milestone:** connect to a manually supplied KiwiSDR, tune 14.074 MHz upper sideband, normalize to 12 kHz mono PCM and print real FT8 messages in the headless CLI. Compare results with a trusted decoder on the **same recording**. No directory, GUI or other receiver is required for this test.
- Repeat independently for FT4 on its own preset and 7.5-second schedule. Evaluate [ft8_lib](https://github.com/kgoba/ft8_lib) and [ICOMzero](https://github.com/unagisan69/ICOMzero)'s native frontend.
- Validate JS8 independently against [JS8Call](https://github.com/js8call/js8call). Evaluate [gfsk8-modem](https://github.com/jfrancis42/gfsk8-modem) with known frames, submode timing and multi-frame message assembly. An FT8 decode is not a JS8 test.
- **Gate before expanding sources:** benchmark all three modes on Cardputer Zero. Require correct known messages, no spurious results on noise controls and no growing backlog over consecutive slots. Document missed messages, timing uncertainty and resource usage for each mode.

#### Phase 1 evidence and limits

Short headless Cardputer Zero test: two consecutive slots per mode at real-time pace over the LAN (Kiwi WebSocket replay through SSH, not public RF). FT8 and FT4 used the recordings above, JS8 used the synthesized WO7I vector. No reported sequence discontinuities, missed deadlines, noise-control decodes or throttling. CPU is the process average as a percentage of all four cores.

| Mode | Worst decode / period | Peak RSS | CPU | Result |
| --- | --- | --- | --- | --- |
| FT8 | 276 ms / 15 s | 26.89 MiB | 0.66% | One reference message per slot |
| FT4 | 552 ms / 7.5 s | 26.77 MiB | 1.40% | 14/18 streamed, 15/18 on file replay |
| JS8 Normal | 3197 ms / 15 s | 69.39 MiB | 3.50% | Both heartbeat slots decoded |

The file replay missed `AC6BW KR9A R 559 WI`, `CQ RU W0FRC DM79` and `W7BOB KJ7G RR73`; streaming also missed `W9JA PY2APK RRR`. Separate nine-slot JS8 file replay completed in 18.8 s. The maximum measured temperature across tests was 54.8 °C. At this milestone, arrival-based UTC alignment was approximate and public KiwiSDR reception, longer sessions, live tuning accuracy, UI and speaker load were unverified; later sections record what has since been checked (live KiwiSDR decoding in the off-air entries, KiwiSDR GPS time on IQ streams under the transports).

### 2. Expand the receiver engine

Headless CLI: `zerodx kiwi-iq HOST`, `zerodx spy HOST`, `zerodx rtl_tcp HOST` or `zerodx rtl-usb INDEX` feed a common 12 kHz upper-sideband demodulator. `zerodx devices` lists dongles. For offline replay, `zerodx iq FILE.cu8 --rate 240000 --mode ft4` expects unsigned interleaved I,Q centered at the dial. Use `--start-ms` for the first sample's UTC epoch; otherwise the recording starts on a slot boundary. `--save DIR` on live sources saves demodulated slots, not raw IQ.

Build with libusb-1.0 development headers. CMake uses system librtlsdr when available, otherwise a pinned Osmocom driver. Use `--direct 1` or `--direct 2` only for a compatible I/Q branch, or `--upconverter-hz 125000000` for a matching external converter. Keep `--frequency-hz` at the actual RF dial. USB selection by `serial:ID` avoids dependence on device order. No network discovery is performed.

The TCP transports are plaintext. Only use trusted endpoints. rtl_tcp reapplies tuning on one bounded reconnect and discards an initial settling interval but cannot verify server tuning. SpyServer requires confirmation of the requested center. Some servers ignore most retunes even with control: on 2026-12-20, 84.104.12.141:5555 (Airspy One behind an HF upconverter, SpyServer 2.0.1822 on 32-bit Windows, centre stuck at 7.050 MHz) confirmed a new centre in 2 of 14 raw-protocol attempts, under several setting orders including ZeroDX's. A directory snapshot taken afterwards listed no other clients, but nothing was recorded during the attempts, so the cause is unconfirmed (most likely the server or its configuration). ZeroDX reports *SpyServer did not confirm requested IQ frequency* there. Capture timestamps use estimated arrival time and `--delay-ms`, except on KiwiSDR IQ (Listen, `kiwi-iq` receivers, HFDL, CLI `kiwi-iq`): there a packet's GPS time anchors the stream when it is trusted (`kiwi_gps_utc_ns`). Per the firmware (`rx/rx_sound.cpp`), the SND IQ header holds the GPS solution age and the GPS second of the week with nanoseconds of the packet's first sample, corrected for the Kiwi's filter delay; zeros in a stream's first packet and when the owner withholds timestamps, age 255 without a GPS clock, age capped at 252. ZeroDX trusts a stamp below the cap whose packet ends within 5 s of its arrival, taking the week from the arrival and GPS = UTC + 18 s; otherwise it keeps the arrival estimate. The first packet is held one packet (43 ms) and dated from the second. Open: the firmware writes the previously computed time (`last_gpssec`) into each header, and whether that dates the packet's own first sample or the one before was not traced through its buffering, so absolute time is uncertain by up to one packet (43 ms at 12 kS/s); the measured delays below would then be up to 43 ms shorter. A genuine stamp of exactly 0 s 0 ns (the instant of a week rollover) is indistinguishable from a withheld one and falls back to arrival. Mono Kiwi audio (FT8/WSPR on directory KiwiSDRs) has no timestamps and keeps the arrival estimate. *Measured 2026-12-20 (Mac on NTP, 6 ms):* three public KiwiSDRs sent stamps, solution age 0-2 s; packets arrived 91-498 ms after their last sample (median 130-234 ms; 10-90% spread 38-165 ms), the error the arrival estimate carries. FT8 on 7.074 MHz via jk1lot: GPS-timed decodes (53, two runs) have a median time offset 0.08 s earlier than arrival-timed ones (27, PCM), as expected; the absolute offset (0.80 s against the nominal 0.5 s) also holds the stations' clocks and ZeroDX's demodulator delay, not separated. *Tests:* `kiwi-redirect` (captured stamp, zeros, ages 251/252/255, UTC-labelled stamp, 4/6 s window, week boundary both ways), `kiwi_iq-protocol` (firmware-like stamps 3 s behind: the slot follows them; fake stamps fall back; fails without the first-packet hold). The Cardputer's clock is NTP-synchronized (11 ms). Offline protocol tests are not confirmation of RF reception.

- Feed SpyServer, RTL-SDR USB and rtl_tcp IQ through local demodulation into the same tests. Replay identical RTL sample bytes with different chunk boundaries through both RTL paths and require matching decoded messages and RF frequencies. Compare all sources, including Kiwi audio and IQ, for timing errors, gaps, bandwidth and sustained decode yield. Different antennas and propagation conditions are not a controlled decoder comparison.
- Confirm restricted SpyServer tuning is respected, USB works offline and rtl_tcp reconnects without combining old and new samples.

### 3. Complete listening and capture

Desktop CLI preview (SDL2 media output and libpng; not the Phase 4 LVGL interface):

- `zerodx replay FILE.wav --monitor` plays the normalized channel and shows the spectrum and scrolling waterfall. Use `--play` for audio alone, `--scope FILE.png` for a 320×170 snapshot without opening a window. The waterfall follows the input; only playback rewinds. Space pauses audio, Left/Right seek five seconds, L returns to the live edge, M mutes, +/- changes volume, Up/Down moves the cursor, F toggles a narrow filter and Esc stops capture. `--filter 300:2700` applies only to listening. Decoder input and recorded samples stay unfiltered.
- `--history 60 --export recent.wav` writes the most recent minute at exit. R snapshots the current buffer during monitoring. Use `--history 240` or `--save DIR` to preserve full WSPR periods. A sample gap discards pre-gap history. WAV comments preserve the UTC estimate to a 12 kHz tick. File input without a timestamp uses a relative clock.
- `zerodx iq FILE.cu8 --rate 240000 --frequency-hz 14074000 --iq-seconds 10 --sigmf capture` writes a `cu8` SigMF data/metadata pair. I snapshots IQ during monitoring with `--iq-seconds` enabled. Reserve two bytes per complex sample plus temporary snapshot space; the IQ ring is limited to 64 MiB. Use `zerodx iq capture.sigmf-data --rate 240000` to replay; supply the rate, dial and timestamp from the metadata.
- `--mode cw --tone 700` decodes continuous keyed audio at a chosen pitch, defaulting to a 14.060 MHz USB dial. `--mode wspr` uses 14.0956 MHz USB and full UTC-aligned 120 s windows. The pinned WSJT-X 150426_0918.wav fixture starts at Unix ms 1430039880000. WSPR uses native receive-only rtlsdr-wsprd and FFTW; no spots are uploaded.

- Deliver spectrum, waterfall, audio, filtering, rewind and export. Replay a saved pre-roll across a ring-buffer wrap and verify timestamps, sample order and uninterrupted live decoding. Validate CW on known text and WSPR on complete UTC-aligned two-minute windows before enabling those presets.

### 4. Deliver activity-first operation

- Implement live directory refresh, selection history, automatic connection and manual override. Exercise full/unreachable receivers, restricted tuning, stale feeds, empty results, expired sessions, NEXT and LOCK.
- Test all four band/receiver combinations with a controlled UTC clock and replayable streams. Cover daylight, night and unknown-location defaults, recent activity overriding defaults, stale external reports and offline selection. Start mid-slot, inject gaps and spectral peaks without decodes, then confirm only on a valid message from the current pair. Verify cancellation, exhausted budgets, locked reconnection, no leaked slots and no automatic hopping after success.
- Build keyboard views for tuning, source selection, decoding, recording and replay. Verify in the simulator and on hardware that browsing, muting and refreshing leave reception intact.
- Check the native 320×170 layout in both themes. Follow a search into a confirmed decode, expand and collapse the waterfall, read a multi-frame JS8 message and return from the map. Verify readable status labels, no clipped controls, preserved selection and no stale traces after a band change.
- **USB acceptance:** run offline on Cardputer Zero with an HF-capable dongle. Verify host power, device permissions, supported driver and HF path. Test an unsupported band, gain and PPM changes, upconverter frequency mapping, busy device, unplug/replug and LOCK. Confirm USB-only operation makes no network requests.
- **rtl_tcp acceptance:** test a real server on the default and a custom port. Exercise a fragmented header, invalid magic, odd-length reads, stalled stream, retune and reconnect. Confirm no old samples reach the next decoder window. Test AUTO failover and LOCK across both RTL transports.
- Package for ARM64 with the required RTL runtime libraries. Declare `additional_hardware` for USB and `network` for remote sources; verify unprivileged USB access separately. Test a clean install, launch, sustained listening, exit and reconnect. Verify no open USB handles, stale sockets or busy receiver slots remain.

### 5. Add station intelligence and DX Hunter

- **J — Reception log.** Live reports only, newest first. **4** searches text, calls, grids, prefix countries and receivers. **5/6** cycle band/mode, **7** filters to the selected receiver, **8** clears. **F/X** move by row, **Z/C** change pages, **U** refreshes, **Enter** opens one report, **G** maps the current page or report, **S** summarizes all filtered results by receiving site. These are reports, not QSOs.
- **G — Paths.** Pink marks the receiving antenna; green marks the estimated center of the transmitted locator. Cyan traces the shortest great-circle path. A profile can specify `grid` (4/6/8 characters) instead of `lat` and `lon`. Unknown endpoints have no distance. Changing a profile does not move earlier reports. No coordinates are inferred from a prefix.
- **I — Offline lookup.** **4** queries a call, grid, or exact frequency in Hz. **5** cycles ITU regions, **6** cycles simultaneous schedule matches, **7** shows source versions and age. Matches are **likely**, never evidence of a signal. Set `itu_region` (1, 2 or 3) on a receiver for regional preset selection. Manual tuning remains independent.
- **Y — DX Hunter.** Select the mode on Home. In Hunter **4** moves the band cursor, **5** toggles a band, **6** edits space-separated watched calls, **7** toggles new-country alerts and **8** starts or stops. **A** reviews alerts. Use a verified USB device or a saved receiver you have permission to scan with `"allow_hunt":true`. At least two selected bands must work on the same receiver. Directory entries are never used. The receiver stays pinned; **N** skips a dwell, **K** stops. Session limits span retunes. Starting a new tune or replay ends rotation.
- Dwell: four complete FT8 slots, eight FT4, ten JS8 Normal, one WSPR or 45 seconds of continuous CW audio. Normal discovery still stops on success. Watch alerts are once per call per hunt. A new country means a prefix estimate not seen in retained live history or earlier this session. Replay, unresolvable sender hashes and unstructured CW text do not create country alerts.

#### Offline sources and updates

No automatic dataset downloads. Prefix and territory estimates use original rules based on [ITU allocations](https://www.itu.int/gladapp/Allocation/CallSigns), [CEPT](https://docdb.cept.org/download/4541) and [ARRL prefix facts](https://www.arrl.org/country-lists-prefixes), not a complete DXCC roster. Regional receive labels use the [ITU amateur handbook](https://www.itu.int/dms_pub/itu-r/opb/hdb/R-HDB-52-2026-PDF-E.pdf) and [IARU Region 1](https://www.iaru-r1.org/wp-content/uploads/2021/06/hf_r1_bandplan.pdf), not national operating permissions. The map uses public-domain Natural Earth land outlines.

| Source | Update and reuse decision |
| --- | --- |
| [CTY.DAT](https://www.country-files.com/contest/) | Rolling release IDs; [notice required for redistribution](https://www.country-files.com/copyright/). Not bundled. |
| [EiBi](https://www.eibispace.de/dx/README.TXT) | Seasonal and dated revisions; free to copy, distribute and use in third-party software (README section A). Bundled as `assets/eibi.tsv`, normalized by `tools/eibi_data.py SEASON` from the CSV database; rerun each season (B26 runs to 28 March 2027). A newer `eibi.tsv` in the configuration folder replaces the bundled one; a malformed one is reported and the bundled one is used. |
| [HFCC](http://www.hfcc.org/data/public_access_HFCC_database.phtml) | Seasonal coordination data with ongoing corrections; no blanket redistribution grant established. Use authorized local data only. |
| [HFDL](https://github.com/szpajder/dumphfdl) | System tables change over the air. A channel assignment is not a UTC schedule, and the decoder license does not license operator data. No table bundled. |
| [NAVTEX](https://navcen.uscg.gov/navtex-maritime-safety-broadcasts) | Check dated national notices. [USCG terms](https://www.uscg.mil/disclaim) do not extend to [IMO](https://www.imo.org/en/about/pages/imo-website-terms-and-conditions-of-use.aspx) data. No global table bundled. Not for navigation. |
| [WeatherFax](https://www.weather.gov/media/marine/rfax.pdf) | Check revisions and operator notices. [NWS terms](https://www.weather.gov/disclaimer) exclude separately marked content; no third-party schedule bundled. |
| Time signals | Nominal timings from [NIST](https://www.nist.gov/pml/time-and-frequency-division/time-distribution/radio-station-wwv) and selected facts adapted from the BIPM [2025 Time Signals report](https://webtai.bipm.org/ftp/pub/tai/annual-reports/bipm-annual-report/TIMESIGNALS/timesignals_2025.pdf) under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). [CHU retirement](https://nrc.canada.ca/en/chu-short-wave-station) limits historical matches. Review annually and on station notices. |
| [NCDXF/IARU](https://www.ncdxf.org/beacon/beaconlocations.html) | Nominal ten-second slots, no live status. Check the [operator FAQ](https://ncdxf.org/beacon/beaconfaq.html) before adding an updater. No status service polled. |

For additional authorized schedules place `schedules.json` in the configuration folder and restart. Include a source, version and update date. UTC weekdays use Monday=1 through Sunday=7. Start dates and times are inclusive; ends are exclusive. Overnight windows belong to their start day. Invalid imports are ignored as a unit; check **I → 7** for errors. Limits: 2 MiB, 32 catalogs and 16,384 rows.

```json
{"schema":1,"catalogs":[{"source":"Example Radio","version":"B26-r2","updated":"2026-12-01","rows":[{"service":"Broadcast","station":"Example Radio","hz":6070000,"from":"2026-12-01","until":"2027-03-28","weekdays":[1,3,5],"start":"23:50","end":"00:10"}]}]}
```

#### Acceptance

- Build searchable station history, reception maps and offline lookup. Start with regional band plans, Maidenhead grids and callsign prefixes. Evaluate CTY.DAT, EiBi, HFCC, HFDL, NAVTEX, WeatherFax, time station and NCDXF data. Check redistribution and update terms per dataset; retain version and age. Label scheduled matches as likely, not confirmed.
- DX Hunter cycles configured bands with mode-specific dwell times, alerts on watched callsigns or new countries and summarizes paths by receiving location. Respect public receiver policies. Verify known grid distances, UTC schedule boundaries, missing coordinates and replay exclusion from live statistics.

### 6. HF Lab — offline evaluation

Press **7 Files**, choose a mono PCM16 WAV with **4/5**, then **7 Lab**. Stop an active session first with **K**. In Radio Lab, **4** cycles WAV modes, **5/6** adjust the displayed parameters, **7** runs replay and **8** returns. **D** sets the original USB dial in Hz. **U** sets the Unix UTC milliseconds of the first sample. Blank restores the file metadata. Use **T** for theme. No network, uploading, radio tuning, Hunter alerts or live station logging occurs from a lab replay.

| Lab mode | Input and interpretation |
| --- | --- |
| RTTY | 45.45 baud, 170 Hz shift. **5** sets the upper tone (2125 Hz default); **6** reverses mark/space. **B** toggles 5N1.5 / 5N1. **A** switches international ITA2 / US TTY figures. |
| BPSK31 / 63 / 125 | Varicode text at 31.25, 62.5 or 125 baud. Set the carrier center (1000 Hz default); include the phase-reversal preamble. |
| SSTV | Include the VIS header. Martin M1/M2, Scottie S1/S2, Robot 36/72, PD50/90/120/160/180/240/290. |
| WeatherFax | IOC 576 at 120 lines/minute. Include phasing. Black 1500 Hz, white 2300 Hz, or reverse. A sustained 450 Hz stop is required for a complete chart. Maximum 3000 rows. |
| NCDXF | Complete 10-second UTC slots. Dial plus audio tone must equal 14.100, 18.110, 21.150, 24.930 or 28.200 MHz. For 700 Hz audio on 20 m use 14099300 Hz USB. Offset, drift and narrowband dash SNR describe local measurements. Expected identity is schedule-only, not a decoded ID. |

Images appear progressively. **4 Save** on a recovered frame writes PNGs to `images/` in the configuration folder. Only recovered rows are saved; incomplete frames carry a partial label in both filename and metadata. Use the CLI for multiple frames in one file. The 60-second pre-roll does not cover most full images; use a full-length WAV for those modes.

```
zerodx hf rtty input.wav --tone 2294 --reverse --us-tty
zerodx hf psk31 input.wav --tone 1000
zerodx hf sstv input.wav --frequency-hz 14230000 --images output
zerodx hf fax input.wav --images output
zerodx hf beacon input.wav --frequency-hz 14099300 --start-ms 1767225600000
```

Use `--stop-bits 1` for short-stop RTTY. The GUI executable accepts `--hf` instead of the desktop CLI's `hf` for headless evaluation. Exit codes: 0 for text, a qualifying measurement or at least one complete frame; 2 for no complete result (including partial-only images); 1 for errors. No overwrite of existing PNGs.

Reference protocols: [G3PLX PSK31](https://www.arrl.org/psk31-spec), [SSTV modes](https://www.classicsstv.com/downloads/daytonpaper.pdf), WMO-No. 386 §5 and the [Bureau of Meteorology fax profile](https://www.bom.gov.au/marine/radio-sat/tech-voice-fax.shtml), [NCDXF controller timing](https://www.ncdxf.org/beacon/beaconcontroller.html). [FLdigi](https://github.com/w1hkj/fldigi/blob/master/configure.ac) is a useful standalone comparator; its FLTK/audio dependency chain and [GPLv3](https://github.com/w1hkj/fldigi/blob/master/COPYING) integration obligations are not included in these native implementations.

Independent replay references (not redistributed): [W6IWI](https://w6iwi.org/rtty/audio/websdr_recording_2022-06-14T23_08_37Z_14086.0kHz.wav) at 62.750–77.200 s with the RTTY settings above, [Commons RTTY](https://commons.wikimedia.org/wiki/File:RTTY.ogg) at 1085 Hz reversed with one stop bit, [Scott Harden BPSK31](https://github.com/swharden/psk-experiments/blob/master/data/sample-dog-bpsk31.wav) at 1000 Hz, and [JO1PTD PSAT audio](http://yutoribito.cocolog-nifty.com/ham/2015/05/xi-v-1506-1.html) at 311 Hz. The [US TTY figures table](https://deramp.com/downloads/teletype/Model%2015/Teletype%20Baudot%20Codes.pdf) places the apostrophe at FIGS-J, not FIGS-S. [PySSTV 0.5.10](https://github.com/dnet/pySSTV) generates independent Martin M1, Scottie S1 and PD120 rasters. Compare PD against both the original and the studio-range interpretation: Pillow supplies full-range YCbCr, while this receiver uses studio-range levels.

**Phase 6 evidence and limits.** Eleven headless WAV replays on Cardputer Zero passed: W6IWI RTTY, Harden BPSK31, generated BPSK63/125, stepped beacon audio, Martin M1, Scottie S1, full and interrupted PD120, and full and interrupted WeatherFax. Peak process RSS was 35.1 MiB, maximum sampled temperature 54.8 °C, throttling flags zero before and after. The launcher stayed active and the temporary binary did not replace the installed package. These are accelerated decoder measurements, not live RF, speaker or display load. The simulator recovered the complete 640×496 PD120 image and marked a cut after 246 rows as partial. No receiver connection was used for these checks.

Experimental modes remain outside live AUTO until each has reference, live RF and device evidence. WSPR retains its separate complete 120-second UTC decoder. The remaining candidates below are not selectable based on a frequency or schedule alone.

### 7. Aviation and maritime replay

**Offline evaluation only. Not for navigation, flight operations or distress monitoring.** Choose **7 Files → 7 Lab**. For WAV files press **4 Mode**, then **7 Run**. Use **D** for the recorded USB dial and **U** for first-sample Unix milliseconds. These are not transmitter coordinates. Schedule matches are hints, never confirmed receptions. For marine FSK, RF center = USB dial + audio center.

- **NAVTEX**: [M.476](https://www.itu.int/rec/R-REC-M.476-5-199510-I/en) collective forward error correction, 100 baud, 170 Hz shift. The receiver requires an intact `ZCZC` header, message and `NNNN` terminator. Conflicting copies invalidate the bulletin. Station/subject/serial repeats are suppressed within a capture for 72 hours except serial `00`. **SITOR-B** recovers collective NBDP text, not selective ARQ. No location parsing from bulletins. The [IMO slot plan](https://wwwcdn.imo.org/localresources/en/OurWork/Safety/Documents/Documents%20relevant%20to%20GMDSS/MSC.1-Circ.1403-Rev.2.pdf) uses ten-minute B1 slots on a four-hour cycle. Check 490000, 518000 or 4209500 Hz in offline lookup. Slot letters are reused geographically.
- **Marine RTTY**: [DWD 50 baud, 450 Hz shift](https://www.dwd.de/DE/derdwd/it/_functions/Teasergroup/sendeplan_rtty.pdf?__blob=publicationFile&v=2), default 1000 Hz center, **6** reverses polarity. Look up 4583000, 7646000 and 10100800 Hz. Framed text only, no message-level integrity or map.
- **HF DSC**: [M.493](https://www.itu.int/rec/R-REC-M.493-16-202312-I/en) distress, routine individual/group calls and urgency position requests/acknowledgements. Require character checks, consistent diversity copies, EOS and ECC. Skip unsupported formats. Duplicate window: 15 seconds. For DSC, SITOR-B and NAVTEX the center defaults to 1700 Hz.
- **SELCAL**: [classic 16 tones](https://asri.aero/selcal/how-selcal-works/), two timed pairs, ten-second repeat suppression. An alert code alone does not identify an aircraft or its position.
- **VOLMET**: listen to a demodulated voice recording. Press **M** to toggle sound and **5/6** to adjust volume. No speech recognition. [Shannon VOLMET](https://www.airnav.ie/AIRAC_SEPT_2026/2026-09-03-AIRAC/html/eAIP/EI-GEN-3.5-en-IE.html) nominal H24 lookup at 5505000 and 8957000 Hz. Headless replay is silent unless `--listen` is explicitly requested.
- **HFDL**: select a `.jsonl` export from [dumphfdl](https://github.com/szpajder/dumphfdl), or a single channel of unsigned interleaved `.cu8` IQ with the channel centered in the recording. For IQ use **4 Rate** (12000–192000 complex samples/s) and **5 Center** (2000000–30000000 Hz in whole kHz). Install `dumphfdl` separately on PATH for raw IQ; no helper is required for JSONL. Tested helper target: dumphfdl 1.7.0 with [libacars](https://github.com/szpajder/libacars) 2.2.3, GLib, libconfig++, liquid-dsp and single-precision FFTW. One channel, one FFT thread, no network output. Timestamps from offline helper processing are not proof of RF capture time.

Only accepted reports with an explicit position and identity in the same message appear under **7 Map**. The map retains up to 32 reported fixes per replay; **4/5** change selection. No extrapolation, schedule-derived fixes, or transfer to live station history. HFDL checks the native decoder's integrity flags and supported message structure for HFNPDU, ACARS, ADS-C and CPDLC. Imported JSON is not authenticated; it cannot independently prove radio-frame CRCs.

```
zerodx hf navtex bulletin.wav --tone 1700 --frequency-hz 516300
zerodx hf dsc call.wav
zerodx hf selcal alert.wav
zerodx hf volmet speech.wav --listen
zerodx hf hfdl messages.jsonl
zerodx hf hfdl channel.cu8 --iq-rate 20250 --frequency-hz 21931000
```

Use `zerodx --hf` on the packaged device instead of the desktop CLI's `zerodx hf`. [Independent HFDL IQ reference](https://www.sigidwiki.com/wiki/File:Skip.land_2024-11-05T21_18_09Z_21931.00_iq.wav.zip) for local evaluation only; recording and optional helper not redistributed.

**Phase 7 evidence and limits.** Eleven temporary headless replays passed on Cardputer Zero. The 127.3 s, 20,250 complex samples/s HFDL recording took 8.0 s including helper startup and shutdown. The sampled combined process RSS peaked at 64.2 MiB (sum may count shared pages twice); no throttling flags. The device matched all 32 reference protocol trees for the same CU8 conversion. Eight aircraft position reports and five ACARS reports passed the supported-content checks; noise yielded none. The helper previously missed the last ACARS message intermittently with 64 KiB reads. Limiting its eight-block input queue to two seconds of samples recovered the reference on retest; this is not a guarantee for other captures. ADS-C, CPDLC, maritime and SELCAL checks used generated fixtures. VOLMET verified audio processing, not reception or physical speaker output. No live RF acceptance or change to the installed app.

### 8. Wideband and digital voice — Radio Lab

**Replay only.** Put recordings you are authorized to use in `recordings/`. Press **7 Files → 7 Lab**. The selector follows the input format. Normalized speech, discriminator samples and complex IQ are not interchangeable. No live tuning, receiver benchmarking or new AUTO routes are implied. Live RF, antenna/receiver coverage and sustained performance on the Cardputer remain unverified.

| Input | Modes and requirements |
| --- | --- |
| Channel-centered `.cu8` | Interleaved unsigned 8-bit I, Q. **4** actual complex sample rate, **5** RF center in Hz, **6** mode, **7** run. The file carries no sample-rate tag; do not guess it. |
| Mono PCM16 `.wav` | Demodulated Bell 202 audio for APRS and AM audio for VHF ACARS. The lab converts audio to 12 kHz. Use **4** for mode. |
| Flat discriminator `.dis` or `.wav` | Exactly 48 kHz mono S16LE, without de-emphasis, voice filtering or squelch. AIS, RS41, POCSAG, FLEX, DMR, D-STAR, M17 and YSF. The lab preserves the original symbol clock. **4** cycles modes; **6** chooses the DMR slot. |
| `.jsonl` | **6** selects `dumphfdl` or `dumpvdl2` exports. Imported records are unverified; no text-derived geographic fixes. |

**Playback and signal limits**

- **AM, NFM, WFM/RDS:** use centered CU8 at 48 kS/s or above for AM and NFM, 240 kS/s or above for broadcast FM. AM covers 0.1–30 MHz and the 118–137 MHz airband; NFM accepts 25–1000 MHz; broadcast FM accepts 64–108 MHz. The monitor is 12 kHz mono, not stereo hi-fi. **B** switches 50/75 µs de-emphasis. RDS needs all four block checks and four matching PS segments from the same PI for the station name. No RadioText. Audio starts muted; **M** toggles playback, **5/6** change only the lab volume.
- **APRS / AIS:** AX.25 UI with FCS and 1200-baud AFSK; explicit uncompressed APRS station, live object or item positions only. AIS takes one discriminator channel at a time (161.975 or 162.025 MHz); supports types 1–3, 18, 19 and 27. Unavailable coordinates never get replaced by an older position.
- **Aircraft:** VHF ACARS MSK requires synchronization, parity, block check and termination. A text mention of coordinates is not a position. VDL Mode 2 uses an optional external [dumpvdl2](https://github.com/szpajder/dumpvdl2/tree/v2.7.0) on PATH, 136 MHz channels in 25 kHz steps through 136.975 MHz, and CU8 rates that are multiples of 105 kS/s. The AVLC header may be available even when the ACARS payload is incomplete. IQ helper timestamps are processing time. **ADS-B** requires 1090 MHz centered at exactly 2 MS/s; DF17 only, no CRC repair. Only a valid same-address odd/even airborne CPR pair within 10 seconds can supply a fix.
- **Pagers:** POCSAG 512/1200/2400 automatic rate detection; FLEX 1600/2 alphanumeric, complete single-frame messages only. Native BCH and parity checks; do not rely on the Debian `multimon-ng` 1.3.1+dfsg FLEX backend for integrity. That build emitted altered text on damaged synthetic pages. No live paging or unsolicited logging.
- **Sensors / sondes:** Fine Offset OOK weather sensor files at 250 kS/s: WH2 at 433.920 MHz, [legacy WH1080](https://www.pittnerovi.cz/jiri/hobby/electronics/meteo/index.html) at 868.100–868.500 MHz. Not newer FSK models, a generic scanner or TPMS. [rtl_433](https://github.com/merbanan/rtl_433) remains a broader comparison tool. Vaisala [RS41](https://github.com/rs1729/RS/blob/master/rs41/rs41.txt) accepts complete CRC-checked standard/extended frames with same-frame serial, GPS time and valid ECEF coordinates. Altitude is ellipsoid height. No Reed–Solomon repair or invented UTC beyond the leap table.
- **Digital voice:** DMR selects the first clear slot by default and does not mix slots. D-STAR includes callsigns and slow data. M17 handles clear Codec2 voice and voice+data. [YSF](https://connect.yaesu.com/indivisual/wp-content/uploads/2024/12/C4FM_digital.pdf) displays validated frame and callsign metadata, **not speech**. The original desktop speech-export commands below retain their 8 kHz output.

Desktop examples (`zerodx --hf` on the ARM64 build):

```
zerodx hf am airband.cu8 --iq-rate 48000 --frequency-hz 125000000 --listen
zerodx hf wfm radio.cu8 --iq-rate 240000 --frequency-hz 99100000 --deemphasis 75 --listen
zerodx hf adsb aircraft.cu8 --iq-rate 2000000 --frequency-hz 1090000000
zerodx hf vdl2 channel.cu8 --iq-rate 105000 --frequency-hz 136975000
zerodx hf aprs packet.wav
zerodx hf rs41 balloon.dis --frequency-hz 403000000
zerodx hf dmr repeater.dis --slot 2 --listen
```

**Further evaluation, not selectable:** dPMR and NXDN48/96 need validated traffic frames and codec/protection checks. P25 Phase 1 C4FM and simulcast IQ need separate validation; Phase 2 needs slot and site context. Trunk following needs synchronized grants, channel maps and traffic, not one discriminator file. Auto-identification needs repeated protocol-specific validation and an unknown state. Do not enable these from a symbol-rate match.

**Distribution gate:** keep this build for local evaluation. Review the actual linked components and their notices, source and relinking obligations before public distribution. libm17 is GPL-2.0-or-later; Codec2 is LGPL-2.1; DSDcc FEC is GPL-3.0-or-later. The [pinned mbelib-neo component status](https://github.com/arancormonk/mbelib-neo/blob/2c67e24173963651e8e237c2032fa6c9714bbd9d/legal/status.md) and [patent review](https://github.com/arancormonk/mbelib-neo/blob/2c67e24173963651e8e237c2032fa6c9714bbd9d/legal/patents.md) do not establish blanket AMBE+2 or combined-library clearance. Do not redistribute comparison recordings or external decoder binaries with the app.

**Reference checks:** use `ctest --test-dir build -R 'wide-|hf-ui' --output-on-failure` on the desktop. Compare against [WH1080 recordings at 868.140 MHz](https://github.com/merbanan/rtl_433_tests/tree/master/tests/fineoffset/fineoffset_wh1080/01), [published ADS-B airborne frames](https://mode-s.org/1090mhz/content/ads-b/3-airborne-position.html), [tinyflex](https://github.com/Theldus/tinyflex/tree/e0496db6babf33b0ae2bf50ea198dbd72fe19c03) and [VDL2 test recordings](https://github.com/airframesio/xng/releases/tag/bench-fixtures-v1). For raw VDL2 IQ, install the helper **and its runtime libraries** separately. The tested ARM64 build used libacars 2.2.3, GLib, PCRE2, libatomic1, libxml2, libjansson4, liblzma5 and zlib. JSONL import needs no helper.

### 6–8. Live acceptance and remaining candidates

These are candidates, not release commitments. Enable each mode only after known-answer replay, live reception and a device resource check.

- **6 — HF text, images and propagation:** verify recovered text or images against reference captures, including interrupted transmissions.
- **7 — Aviation and maritime:** validate message integrity and ensure incomplete reports cannot create invented map positions.
- **8 — Beyond HF and digital voice:** expose only supported activities. Evaluate VHF airband, FM/RDS, APRS, AIS, ACARS and VDL Mode 2; UHF sensors, radiosondes and amateur digital voice (DMR, D-STAR, YSF, M17); and 1090 MHz ADS-B. Verify actual RF coverage, sample bandwidth, sustained throughput and codec licensing. Narrow HF streams cannot substitute for wideband IQ.
- **Digital voice replay:** `zerodx m17 INPUT.wav SPEECH.wav`, `zerodx dstar INPUT.wav SPEECH.wav` and `zerodx dmr INPUT.wav SPEECH.wav [--slot both|1|2]` take 48 kHz mono PCM16 flat FM discriminator recordings or headerless `.dis` (S16LE), not filtered speaker audio. Use a new output filename. These commands do not control a live tuner.
- **M17:** Decode clear 3200 bit/s voice or the 1600 bit/s speech portion of Voice+Data to 8 kHz audio. Use [libm17](https://github.com/M17-Project/libm17) for framing/FEC and [Codec2](https://github.com/drowe67/codec2) for speech, following the [M17 specification](https://github.com/M17-Project/M17_spec).
- **D-STAR and DMR:** use [mbelib-neo](https://github.com/arancormonk/mbelib-neo) for AMBE and AMBE+2 speech. Check its patent and component notices before redistribution. D-STAR reports callsigns and slow text when recovered. DMR requires clear, validated embedded voice link control; partial or unsupported superframes may be silent. Default stereo separates TS1 (left) and TS2 (right); mobile sync without a repeater slot is labeled MS and routed left. Selecting a slot exports only that repeater slot in mono. No trunk following.
- **SONDE:** start with offline Vaisala RS41 telemetry from discriminator recordings. Validate CRC, serial, time, position and altitude before plotting paths. Add live 400–406 MHz scanning only on compatible UHF receivers, not standard KiwiSDR.
- **ZeroWave coverage targets:** evaluate YSF, dPMR, NXDN48/96 and clear P25 Phase 1/2, plus automatic identification. DMR/P25 trunking requires control-channel decoding and coordinated retuning. Plan NFM, aviation AM, broadcast WFM, POCSAG/FLEX, AFSK1200 APRS and 433/868 MHz sensor decoding separately. Evaluate multimon-ng, rtl_433 and rs41mod as receive backends. Spectrum sweep, saved-frequency lists, manual tuning, offline RadioID/talkgroup lookup and per-mode logs are operator features, not protocol decoders.

| Group | Candidates | Validation needed |
| --- | --- | --- |
| Audio and text | CW, RTTY, PSK31/63/125, Olivia, Contestia, MFSK, DominoEX, MT63, THOR, Hellschreiber, FSQ | Compare known text and weak/noisy recordings; assess [FLDigi](https://github.com/w1hkj/fldigi) code and dependencies. |
| Propagation | WSPR, NCDXF beacons, FST4/FST4W, JT65, JT9, Q65 | Start with complete two-minute WSPR windows. Check timing, drift and long-session stability. |
| Images | SSTV (Martin, Scottie, Robot, PD), WeatherFax, MFSK images | Recover sync and image geometry, render progressively, save full-resolution images with reception metadata. |
| Maritime | NAVTEX, SITOR-B, marine RTTY, DSC, NBDP | Verify frequency coverage, scheduled reception, message integrity and duplicate suppression. |
| Aviation | HFDL with supported ACARS, ADS-C and CPDLC payloads; SELCAL; VOLMET listening | Benchmark single-channel IQ and [dumphfdl](https://github.com/szpajder/dumphfdl) dependencies on ARM64. Only plot positions actually reported. |
| Other experiments | FreeDV, DRM, ALE 2G, HF APRS, WWV/WWVH, CHU, DCF77, MSF | Check source bandwidth, frequency coverage, codec requirements and device load individually. |

### Recommended additions beyond the current mode and band list

These are receive-only priorities. Keep broadcast listening separate from digital activity search. Use the receiver's region, usable RF range, antenna and actual stream bandwidth, not the operator's location or the advertised tuner range alone. Keep manual tuning available when a regional channel plan is unknown.

**Status (20 December 2026).** Most additions are built; what is missing is off-air confirmation. Details are in the phase named.

| Addition | Built | Off air |
| --- | --- | --- |
| MW/SW broadcast AM | Yes, phase 10 | Yes: MW and SW stations from Japan and Australia, checked against raw IQ; Cardputer 5% of one core |
| USB/LSB voice, CB | Yes, phase 10 | LSB and USB yes (40 m and 20 m voice, checked against raw IQ); CB not yet |
| JS8 Slow, Fast, Turbo | Yes, phases 11 and 9 (Multi) | Slow yes (3 messages on 40 m, 20 Dec); Fast and Turbo no traffic heard (inconclusive) |
| 60 m digital | Yes, manual only, phase 11 | FT8 yes: one contact decoded on three US receivers |
| 6 m and 2 m weak signal | Yes, manual only, phase 11 | No |
| 630 m and 2200 m WSPR | Yes, manual only, phase 12 | 630 m yes (11 spots on two US receivers); 2200 m yes (PA3GSH twice, matching wspr.live) |
| Longwave, NDB identification | Yes, phase 12 | 400 Hz: WOD read on one UK receiver; 1020 Hz: AW read ×9 on one capture from one Seattle-area receiver (after a reader fix) |
| VHF/UHF channel banks | Yes, phase 13 | FM broadcast with RDS yes; airband, marine and PMR voice no |
| Satellite passes; FT8 Fox/Hound, MSK144, Q65; analog TV | No | — |

Ordinary AM and LSB passed the phase 10 on-air and Cardputer checks. Synchronous AM (**SAM**) and the SSB hang AGC followed, and are checked off air (phase 10).

The original priorities and gates:

| Priority | Addition | Why and acceptance gate |
| --- | --- | --- |
| 1 | **Medium-wave AM and shortwave broadcast listening** | Extend AM replay to live DX listening. Add regional 9/10 kHz MW channel steps, roughly 0.53–1.71 MHz, and SW broadcast presets from 120 to 11 m, especially 49, 41, 31, 25, 19 and 16 m. Test both sidebands, adjustable bandwidth, fading, adjacent channels and schedule hints. Add synchronous AM only after ordinary AM works reliably. |
| 1 | **General USB/LSB voice** | Add listening without a slot decoder, including lower-sideband amateur nets on 80/40 m, upper-sideband nets on 20/17/15/12/10 m, and regional 11 m CB AM/SSB. Verify correct spectral orientation, fine tuning and voice filtering. |
| 1 | **JS8Call Slow, Fast and Turbo** | Complement Normal for weak signals and faster conversations. Use the appropriate symbol clock, passband and period per submode. Check independent reference captures and gap-safe message assembly before automatic detection. |
| 1 | **60 m digital presets** | Fill the gap between 80 and 40 m for FT8, JS8 and WSPR where used. Load national channel or continuous-band profiles; do not assume a universal 5 MHz dial or that every channel fits the whole passband. |
| 2 | **6 m FT8/FT4, then 2 m weak-signal reception** | Extend the existing decoders to sporadic-E and VHF openings. Start with 50.313 MHz FT8 and 50.318 MHz FT4 where appropriate. Add regional 144 MHz presets only with VHF coverage, suitable antenna and stable frequency correction. Do not offer these on a standard HF-only Kiwi. |
| 2 | **630 m and 2200 m WSPR** | Add 474.2 kHz and 136.0 kHz USB dial candidates, respectively. Verify the actual WSPR signal window around 1.5 kHz above dial, not just the dial. Require an LF/MF-capable receiver and antenna and a complete two-minute capture. |
| 2 | **Longwave listening and NDB identification** | Add regional LF broadcast presets where services remain and a tunable roughly 190–535 kHz beacon search. Require repeated Morse IDs; label database matches as estimates and never use them for navigation. |
| 2 | **Regional VHF/UHF channel banks** | Separate 2 m/70 cm repeaters, PMR446, marine VHF, aviation 8.33/25 kHz channels and 10 m FM from HF discovery. Account for country-specific allocations, spacing and the difference between aviation channel designators and carrier frequencies. |
| 3 | **Satellite pass reception** | Start with amateur VHF/UHF APRS and SSTV downlinks. Add pass times and Doppler correction only with observer location, dated orbital elements, current service status and a retunable receiver. Avoid hard-coded schedules for retired services. |
| 3 | **FT8 special traffic and VHF meteor scatter** | Evaluate Fox/Hound message handling, MSK144 and Q65 on suitable reference captures. Only label verified message types; do not infer expedition identity from a frequency alone. |
| Research | **Analog television** | A separate wideband video experiment, not SSTV. Require a known local signal or recording, television-standard-specific bandwidth and sync, and measured USB/network throughput. A wide FFT display or an available SpyServer does not establish usable video IQ. |

For any new band, keep AUTO and DX Hunter opt-in until preset validation, full-window coverage, independent replay, live RF and Cardputer load checks pass. Test an unsupported receiver, a fixed-center server, an upconverter and missing region metadata. A new band label must not silently expand an existing scan route.

### 9. Concurrent decoding and signal identification

#### Live Multi (20 m, 40 m, 30 m)

Stop single-channel reception or Hunter with **K**, then press **U** on Home. **4 Source** cycles Automatic and eligible receivers. **6 Band** cycles the split band 20 m → 40 m → 30 m (setup page only; the band cannot change while running). **5 Modes** opens the seven channel switches: FT8, JS8 Normal, FT4, WSPR, JS8 Slow, JS8 Fast and JS8 Turbo. Use **4/5** to select a row, **6 Toggle** to switch it and **8 Done** to close; at least one channel must stay enabled, and only one JS8 channel (Normal, Slow, Fast or Turbo) can be on at a time. **7 Start** opens one IQ stream centered at 14.086 MHz (20 m), 7.060 MHz (40 m) or 10.136 MHz (30 m). The four original channels start enabled; the three JS8 speed channels start off. Automatic can try up to three receivers on connection failure. A pinned source never silently switches. Multi has its own selection and does not change single-mode AUTO presets.

| Band | Center | Channels (USB dial, slot) |
| --- | ---: | --- |
| 20 m | 14.086 MHz | FT8 14.074 (15 s), JS8 14.078 (15 s), FT4 14.080 (7.5 s), WSPR 14.0956 (120 s) |
| 40 m | 7.060 MHz | FT8 7.074 (15 s), JS8 7.078 (15 s), FT4 7.0475 (7.5 s), WSPR 7.0386 (120 s) |
| 30 m | 10.136 MHz | FT8 10.136 (15 s), JS8 10.130 (15 s), FT4 10.140 (7.5 s), WSPR 10.1387 (120 s) |

JS8 Slow (30 s), Fast (10 s) and Turbo (6 s) share the band's JS8 dial and decode through the same per-speed JS8 decoders as single-mode sessions. The dashboard shows all seven rows with the rate, countdown, complete slots and valid messages per channel. **4/5** select a channel, **6 Read** opens its latest 64 messages. In Read use **4/5** for older/newer, **6 Mode** to cycle channels and **8** to return. **8 Stop** on the dashboard or **K** stops the stream. Valid results appear under **J Log** with their individual USB dials. A slot with no valid messages is not a failed receiver.

Use an available wideband SpyServer or an HF-capable RTL USB or rtl_tcp profile whose coverage includes the selected band's union of channel passbands: 14.0738–14.0990 MHz on 20 m, 7.0384–7.0814 MHz on 40 m, 10.1298–10.1434 MHz on 30 m. Public selection requires a fresh directory result, an idle single-client server with full control and at least 40 kHz advertised bandwidth. Session limits must be unlimited or at least 250 seconds. Narrow Kiwi audio/IQ cannot cover these splits. All three bands fit a 48 kS/s complex IQ stream centered as above. Times are estimated from arrival, so synchronize the device clock. There is no sound or manual retuning during a Multi session. Restart after a stream or decoder error; do not splice samples across gaps.

**Off air, all three bands.** *Desktop, same code, 20 Dec 2026 09:45-09:53 UTC, a Swedish Airspy HF+ SpyServer (83.190.27.154) delivering the full 48 kS/s (two other European servers sent 18% and 42%), 150 s per band:* 20 m FT8 157, FT4 110, WSPR 5 messages (JS8 0); 40 m with JS8 Fast instead of Normal: FT8 79, FT4 16 (JS8 Fast 0, no complete WSPR result in the window); 30 m FT8 52 (FT4 and JS8 0, no WSPR result). No stream fell behind. No JS8 traffic was heard on any band in that window (JS8 Slow was confirmed later that day, phase 11).

**One JS8 channel at a time.** Each JS8 decoder holds the upstream modem's buffers for all five JS8 speeds, about 45 MB; FT8, FT4 and WSPR take about 1 MB each. Seven channels peaked at 184 MB on the desktop, more than the Cardputer has free (about 120 MB with ZeroDX open, which itself uses 40 MB). During a seven-channel load test the Cardputer reset with nothing in the log; the cause was not established, and seven channels were not run on it again. So the picker and Multi itself allow one JS8 channel (Normal, Slow, Fast or Turbo) with FT8, FT4 and WSPR: at most four channels. *Cardputer, 45 s at real-time pace, app closed:* 20 m default 66 MB peak, 40 m 69 MB, 30 m 70 MB, 20 m with JS8 Slow instead of Normal 76 MB; no errors, 59-61 °C, no throttling. *Tests:* `tests/multi_ui.cpp` (a second JS8 channel is refused, a swap is accepted), `tests/multi_sources.cpp` (Multi refuses two JS8 channels before connecting).

**Slow receivers.** Multi needs about 1.5 Mbit/s of IQ (48 kS/s, 16-bit), four times a single-mode session. Many public servers cannot send that over a long route. *Live, on the Cardputer, 20 Dec 2026, raw delivery at 14.086 MHz for 30 s:* 95.99.200.124 sent 21.6 of 48 kS/s, 156.146.139.142 12.3 of 57 kS/s (falling 17-24 s behind), 67.147.128.24 78.7 of 78.1 kS/s. A stream more than 1 s behind real time stops within seconds with "Receiver sends N of M kS/s: too slow for Multi", and Automatic tries the next receiver (up to three); a receiver chosen with **4 Source** reports it and stays. Processing is not the limit: 60 s of 48 kS/s through all four channels takes 20.5 s on the Cardputer (with the app open). On 67.147.128.24 Multi ran 60 s on FT8 and 120 s on all four channels without falling behind, 57-60 °C, no throttling (0 messages: a US receiver at night). *Tests:* `tests/live_multi.cpp` (a 45%-rate stream stops before 5 s, reporting 20-24 of 48 kS/s; a 40 m stream decodes FT8 and JS8 on their 40 m dials), `tests/multi_fallback_ui.cpp` (local rtl_tcp receivers, the first at 40% rate: Automatic moves to the next; chosen, the slow one reports and stays; the band key cycles and a 40 m start tunes 7.060 MHz), `tests/multi.cpp` (every channel of every band fits 48 kS/s; a JS8 Turbo channel decodes in a six-second slot).

#### One recording, multiple 20 m channels

**Radio Lab only, not live AUTO.** Use **7 Files → 7 Lab** on a `.cu8` recording. Choose **20 m split** with **6 Mode** or **Z** from HFDL. Enter **4 Rate** (complex samples/s), **5 Center** (recorded RF Hz) and **U** (Unix milliseconds of the first sample). Use **B Channels** to toggle FT8, JS8 Normal, FT4 and WSPR with **4–7**, then **8 Done**. Start with FT8 alone. Press **7 Run**. The summary shows complete slots, message counts and peak processing budget; **7 Text** opens individual results. No reception log, Hunter activity, uploads or speaker output.

| Channel | USB dial | UTC period |
| --- | ---: | ---: |
| FT8 | 14.074 MHz | 15 s |
| JS8 Normal | 14.078 MHz | 15 s |
| FT4 | 14.080 MHz | 7.5 s |
| WSPR | 14.0956 MHz | 120 s |

The same unsigned, interleaved I/Q samples feed separate frequency translators, USB filters and slot clocks. For each selected dial, allow 100–3100 Hz above dial **plus 300 Hz on each side**. All four together require usable RF from 14.0738 through 14.0990 MHz. A 48 kS/s recording centered at 14.086 MHz covers this; a 22 kS/s recording does not. Nearby passbands can overlap; a decoder must validate its own messages. Use original RF frequencies, not an upconverter's tuner frequency. Audio WAVs and narrow Kiwi streams cannot stand in for this recording.

Desktop example (`zerodx --hf` on ARM64):

```
zerodx hf multi 20m.cu8 --iq-rate 48000 --frequency-hz 14086000 --start-ms 1767225600000 --channels ft8,js8,ft4,wspr
```

Omit `--channels` for FT8 alone or supply a comma-separated subset. Output gives UTC slot start in ms, mode, USB dial Hz, audio offset Hz and text. Supply the actual start time: `0` is an explicit epoch-aligned test reference, not an unknown-time flag. Every selected decoder needs at least one complete UTC-aligned slot. Reject inadequate coverage, incomplete IQ pairs, lost samples during processing or a missed processing deadline. Raw CU8 has no sequence numbers; samples omitted **before** recording cannot be detected from file size alone. Keep the source's capture diagnostics.

The repeatable test combines a recorded FT8 slot, generated FT4, independent JS8 tones and the WSJT-X WSPR example on a common test clock. Compare the four-channel result with individual replays of the same capture, not just a count of decodes. Processing time on a desktop or ARM64 container is not a Cardputer performance measurement. Before enabling live splitting, verify sustained sample continuity, passband, slot deadlines, processor load, memory and temperature on the actual receiver and Cardputer.

With other channels selected, WSPR runs independently with one outstanding decode and its own 120-second deadline. Short-channel processing retains its original deadline. WSPR results may arrive after newer short-channel messages; use the slot timestamps for chronology. Replay waits for the last WSPR result before reporting completion.

#### What is this signal?

On the waterfall, move the cursor with **F/X** and press **V ID**. Check uses the most recent uninterrupted audio (up to 60 seconds), not the speaker's rewind position. **4 Check** takes a new snapshot. **8 Back** leaves the decoder unchanged. A different suggestion requires **7 Switch** or **Enter** to restart the same WAV or reconnect to the same receiver and dial. A gap or receiver change invalidates the result. DX Hunter cannot change modes from this screen.

FT8, FT4 and JS8 Normal require a complete aligned slot and a matching decode at the cursor. The displayed tone spacing, symbol rate and period are **nominal** for that decoder. CW uses the detected pitch and estimated keying speed; switching moves the cursor to that pitch (the CW decoder listens at the cursor) without changing the USB dial or reconnecting. WSPR can show **partial sync** from its tone sequence, not a decoded callsign. A WSPR message still requires a complete 120-second slot.

**Data modes.** When the weak-signal check finds no decode, V ID measures the signal at the cursor and asks that mode's own decoder (`core/hf/identify.cpp`). A mode is named only when the decoder accepts the audio; measurements alone give a description such as "FSK 850 Hz shift, 50 Bd: no decoder accepts it".
- **FSK:** the two tones are read from where the instantaneous frequency dwells, not from spectral peaks (keyed FSK peaks sit outside its tones). The keying rate comes from the shortest common run between tone changes. 170 Hz at 45.45 Bd runs the RTTY decoder in both polarities; it needs 12 or more printable characters, at least 80% letters, digits or spaces. 170 Hz at 100 Bd tries DSC (checked call), then NAVTEX (a complete ZCZC bulletin, at any frequency), then SITOR-B (FEC-checked characters after phasing).
- **PSK:** the power centroid of one narrow signal (at most 260 Hz wide) gives the carrier, and PSK31, PSK63 and PSK125 are each tried; the rate with the most readable text wins under the same text rule.
- **SSTV** needs a VIS header and 16 lines in sync. **WeatherFax** needs either a chart start and 8 lines, or, in the middle of a chart, the 120 lines-per-minute rhythm: the frequency deviation repeats every 0.5 s, and the signal must occupy at least 500 Hz of 1300–2500 Hz.
- **Switch** keeps the dial and starts the decoder at the measured tone and polarity. **A** to another mode clears them.
- A decoder-confirmed data mode outranks CW and WSPR, whose keying and sync patterns FSK can also show (one RTTY tone keys on and off). FT8, FT4 and JS8 results stand.
- *Live (desktop CLI, Heppen KiwiSDR, 20 Dec 2026, 07:48-08:00 UTC, 120 s each, V ID on the last 60 s):*

  | Capture | On air (ground truth) | V ID |
  | --- | --- | --- |
  | 14.070 MHz | PSK31 at 1491 Hz, decoder: "IV3EPM de RW3QW Igor" | **PSK31** with that text (first minute; idle carrier in the last: no PSK text) |
  | 14.070 MHz | MFSK at 2.39-2.61 kHz (about 10 tones, 17 changes/s; not decodable here) | was CW with junk; now Unknown |
  | 7.022 MHz | contest CW at 500, 1500, 2000, 2416 Hz (decoder: GD4EIP 5NN 28 TU...) | **CW** at all four (29-70 Hz wide) |
  | 8.4145 MHz | DSC call, decoder: malformed | was CW; now Unknown, "FSK 165 Hz shift" (speed misread as 2000 Bd) |
  | 7.880 MHz | DWD fax frequency: a pulsed tone at 2320 Hz, no chart | was CW ("E E E N T T T E"); now Unknown |
  | 10.1008 MHz | suspected DWD RTTY (scheduled 50 Bd 450 Hz; tones seen at 1476 and 1925 Hz; not decoded, no decoder here) | **CW** (85 Hz wide). Inconclusive: no ground truth; if it is RTTY, CW is wrong |
  | 518 kHz, 14.083, 14.230 MHz | no NAVTEX, RTTY or SSTV in the window | inconclusive |

  Fixes from this: a CW result needs a narrow signal (120 Hz at most) and a decoded word of two or more characters not only E, T and I. FSK-specific tuning was tried and reverted: without decoded ground truth for DSC and the 50 Bd RTTY it could not be validated. *Tests:* `tests/signal_id.cpp` keeps a pulsed E/T/I-only tone and an 8-tone MFSK signal from being called CW (each fails without its rule).
- *Tests:* each decoder's own test names its mode on a signal off the default tone (RTTY in both polarities, NAVTEX reversed, raw SITOR-B without a bulletin, DSC, all three PSK rates, SSTV Scottie S1, fax chart start and fax rhythm); noise, a plain carrier, random wideband audio and an SSTV picture without its header name no mode. `tests/data_ui.cpp` identifies RTTY while the PSK31 decoder runs, switches, decodes, then switches to WeatherFax. None of this has been qualified on off-air signals yet.

Silence, competing signals and unrecognized modulation can return **Unknown**. A schedule hit is a separate hint at the cursor's RF frequency, not a decoded identity. Untagged recordings have no schedule hint. Identification never creates log entries or starts another connection on its own.

#### Additional sources

Keep OpenWebRX, SDR++ Server and additional hardware out of the source menu. Kiwi audio, Kiwi IQ, SpyServer, RTL USB, rtl_tcp and WAV replay share session callbacks after normalization, but raw IQ coverage, clock quality, cancellation and discontinuities still need a common tested adapter contract. Verify every existing path, including physical USB and sustained hardware-backed rtl_tcp, before widening the receiver list.

### 10. General-purpose HF listening

**L Listen** on Home opens a manual receiver, separate from digital presets, AUTO activity detection and DX Hunter. Stop any existing session with **K** first. Start muted. **4 Mode** cycles AM / USB / LSB / SAM (synchronous AM) / SAM-U / SAM-L, **5 Band** opens the band list, **6 Source** cycles eligible receivers, **7 Start** tunes and **8 Back** leaves. Use **D** to type the dial in Hz, **W** for bandwidth and **U** to refresh sources. The receiver policy still applies. Both Kiwi profile types request IQ here, not the USB-only audio stream. SpyServer and verified HF RTL USB / rtl_tcp paths use centered IQ.

- **Broadcast:** choose 9 or 10 kHz MW spacing for the receiver's region, or a shortwave broadcast bank from 120 m to 11 m. Presets are starting points, not promises of reception. UTC schedule matches are hints, not station IDs. The bottom line shows the first match as *Likely: station [country], language* (at most 34 characters: the language is left out when it does not fit whole, so the line never clips), from the bundled EiBi schedule (8,230 entries, season B26, broadcasters plus some utility stations), the built-in time and utility stations and your `schedules.json`. EiBi covers medium wave only in part, so check the country: at 594 kHz in Japan it lists All India Radio [IND], not the local NHK.
- **Voice and CB:** start with LSB on 80/40 m and USB on 20/17/15/12/10 m. Use the appropriate regional 11 m CB plan or enter a frequency manually. Sideband selection determines which side of the dial is heard. The waterfall shows demodulated audio, not the receiver's entire RF span.
- **While listening:** **4/5** or **Z/C** tune down/up, **6 Step** selects channel or fine tuning, **7 Audio** toggles sound, **8 Stop** returns to setup. **F/X** moves the audio cursor. **V** cycles modes. **B** opens the band list. **+/-** sets the Cardputer's output volume (system-wide, kept after exit; the desktop build changes only ZeroDX's gain), **[ / ]** seeks five seconds, **0** returns to live audio, **R** saves the most recent minute. Open the WAV in Files to listen again without connecting. **G** opens frequency memories.
- **AM scan:** in the band list highlight an AM bank and press **6 Scan**, or press **N** in Listen setup. ZeroDX measures every channel's carrier level on one receiver and lists channels at or above 10 dB as **carriers**, not identified stations; schedule names are hints. **4/5** select, **7 Listen** tunes, **8 Stop** ends a scan early, **6 Rescan** repeats it. While listening, **6 Next** (or **N**) steps to the next carrier in that bank; in setup **N** reopens the results. A scan prefers wideband sources: SpyServer measures six 10 kHz channels per connection at 96 kS/s, RTL USB/rtl_tcp a whole bank per connection, Kiwi one channel per connection. Measured on the Cardputer with a public Airspy HF+: MW 10 kHz (119 channels) took 42 s at 96 kS/s (85 s at 48 kS/s), 0.9 s CPU, 4 MiB, no throttling. KiwiSDR scans one channel per connection: 20 MW channels took 43 s on a Yokohama KiwiSDR (2.2 s per channel) and 72 s on a Sydney one (3.6 s), so a full 119-channel bank takes about 4-7 minutes (20 Dec 2026, desktop; a quiet 26 MHz control read 0.4-0.9 dB, MW channels 25-39 dB). In a crowded MW band about 4% of points between channels also reached 10 dB, so treat weak entries with caution.
- **Airband:** in Listen press **A**, type an ICAO or IATA code or part of a name (for example `WMKK`, `KUL` or `Kuala`) and **Enter**. An exact code opens the airport card; otherwise pick from the list with **4/5** and **7 Open**. The card lists published frequencies (ATIS, delivery, ground, tower, approach, departure, centre). **4/5** select, **7 Listen** tunes in AM, **6 Search** starts a new search, **8 Back**. While listening, **6 Next** steps to the airport's next frequency; manual tuning leaves the card. ZeroDX picks the receiver itself: one that tunes the frequency (Airspy HF+ servers only 60–260 MHz, Airspy One and RTL servers, your own RTL USB or rtl_tcp; never Kiwi) and, for public receivers, lies within a conservative reach of the airport: 80 km for aerodrome services, 200 km for approach and departure, 300 km for area control. The nearest such receiver is pinned for that frequency; the card shows it and its distance. When none qualifies the card says so and shows the nearest receiver's distance instead of connecting far away. Public directory coverage is sparse: on 19 Dec 2026 the nearest public receiver to WMKK was about 1,700 km away, so Kuala Lumpur needs your own RTL-SDR (USB on the Cardputer or rtl_tcp). Your own receivers without a saved location are offered with "distance unknown"; add `lat`/`lon` to a profile, and `low`/`high` covering 118–137 MHz. A plain USB RTL-SDR is treated as 24–1766 MHz. **B** also offers a 25 kHz **Airband** bank and **D** accepts 118–137 MHz; airband is AM only and is not scanned. 8.33 kHz channel designators are converted to their carriers (x.x05/x.x10/x.x15 → block +0/+8.333/+16.667 kHz). Airport data: [OurAirports](https://ourairports.com/data/) (public domain), packaged as `airband.tsv` by `tools/airband_data.py`; a newer `airband.tsv` in the configuration folder takes precedence. Receive only; follow local rules on listening to aviation communications.
- **SpyServer gain:** Airspy One and RTL SpyServers leave scaling to the client; without it their (often forced 8-bit) IQ is silent. ZeroDX sets the device gain to two thirds of its range, calibrates the IQ digital gain on the first 50 ms blocks to about −18 dBFS and restores the server's own device gain on disconnect. Airspy HF+ servers keep their settings. Verified on the Cardputer with a public RTL SpyServer (audio −24 dBFS after AGC). The Airspy One path is covered by the protocol test only; the one public Airspy One tried was too slow to confirm after the fix. Off-air airband voice from a public receiver is not yet confirmed: the ATIS frequencies probed were not audible on the idle receivers available. *2026-12-20 15:40-15:48 UTC, public SpyServers:* ATIS guesses (Haneda 128.8, Prestwick 121.125 on two receivers, Schiphol 132.975) and 1.6-2.5 MS/s captures of 1.5-2.2 MHz of airband (Hiratsuka at 00:45 local, Maryland around BWI, Prestwick area), each 100 ms per 25 kHz channel: no speech found in the captured intervals (the wide captures delivered 8-21 s of the requested 40 s, with transport gaps), so airband stays inconclusive. Ottawa (CYOW ATIS 121.15) and Maryland were often held by other listeners. The strong steady 'carriers' at Haneda and Prestwick sat at the capture centre or at a quarter of the sample rate from it, so most likely receiver DC and spur artifacts of those captures (suspected, not isolated). ZeroDX's airband scan (which keeps channels off its window centres) put whole-MHz frequencies on top on the RTL-SDR at Hiratsuka (120.000 20.9 dB, 125.000, 132.000, 128.000): suspected receiver spurs, not identified stations.
- **Memories:** choose one of five slots using **4/5**. **6 Save** stores the current band, dial, mode, step and filter in that slot; **7 Load** recalls it. Backspace clears a slot. Receiver selection is separate. Tuning changes restart the stream and clear old audio after a short key-repeat delay. Public Airspy selection requires idle single-client access and full control.
- **Filters:** AM bandwidth is 5, 6.4 or 8 kHz total. SSB audio runs from 200 Hz to 2, 2.4 or 3 kHz. **E** cycles bank spacing, 10 Hz, 100 Hz, 1 kHz and 5 kHz. The amateur voice presets use US reference ranges. The 40-channel US/CEPT CB plan follows ascending frequency, so channel 22 is followed by 24, 25, then 23. UK 27/81 uses its own grid.
- *On air, 20 Dec 2026 10:09-10:30 UTC, through `run_listen` (the app's Listen path) on public KiwiSDRs, desktop:* AM on NHK 594 kHz (Yokohama receiver, carrier 46 dB), a Sydney-area MW station on 1233 kHz and Radio Nikkei 3.925 MHz shortwave each played 60 s as one unbroken stream; LSB on a 40 m Japanese voice contact at 7.1078 MHz (signal 7.1051-7.1076 MHz) as well. To confirm the audio is the station and not noise, raw IQ was captured on a second channel of the same receiver at the same time: the voice band of ZeroDX's LSB audio (against a noise-only band of the same audio) follows the raw signal power with correlation 0.92 within 0.1 s, and NHK's 100 ms audio levels follow its raw envelope at 0.60; an independent envelope demodulation of NHK's IQ has the same audio spectrum as ZeroDX's. A Melbourne site dropped both of its receivers after about 9 s (its owner refuses apps, see Phase 16; a Sydney receiver ran 60 s). *Cardputer, same receiver, 60 s each:* AM 4.9% and LSB 5.3% of one core, 12 MB peak, no breaks, 56-57 °C, no throttling. Recordings in `recordings/phase10-2026-12-20/` (not in git). *Finding:* the fast AGC (30 ms gain release, up to 32 dB boost) lifts pauses to speech level: the raw LSB signal swung 0-19.5 dB above noise while ZeroDX's audio level moved 1.8 dB, so silence between words plays as loud hiss. Fixed by the hang AGC below.
- **Synchronous AM and AGC.** **SAM** locks a PLL to the station's carrier and demodulates against it, so selective fading (the carrier dipping below its sidebands) does not distort the audio as the envelope detector does; it is offered on HF only. While receiving, the **SAM** badge is green when locked and grey when not (the bottom line also says *Carrier locked* or *No carrier lock* when no schedule hint is shown); unlocked, SAM plays the envelope like AM. AM and SAM set their volume from the carrier (40 ms average), so a station plays as loud as it modulates: a lightly modulated station is quieter, and **+/-** makes up the difference. USB and LSB use a hang AGC: voice peaks set the gain, which holds for 1 s after the last peak and then recovers at about 14 dB/s, so pauses stay quiet instead of turning into loud hiss. *Tests:* `tests/listen_dsp.cpp` (SSB pause 30 dB down stays at least 20 dB below speech and the gain recovers after a long silence; AM index 0.8 against 0.2 keeps more than 3:1; SAM with the carrier 12 dB below each sideband and 20 Hz off the dial: 2 kHz distortion under 5% where the envelope gives over 20%; SAM 40 Hz off the dial matches AM's level; noise never locks), `tests/listen_ui.cpp` (V reaches SAM, locks on the test signal; screenshots). *On air, 20 Dec 2026 10:42-10:55 UTC, desktop, same Yokohama KiwiSDR:* SAM locked on NHK 594 kHz in 0.3 s and on Radio Nikkei 3.925 MHz at once, never losing lock over 45 s; NHK now spans -50 to -14 dBFS (10th to 90th percentile of 100 ms levels) where the old fast AGC gave 6.7 dB. Radio Nikkei plays about 12 dB below NHK in both AM and SAM, matching its raw modulation (0.032 against 0.108 rms in 300-3000 Hz; most of its envelope variation is skywave fading below 50 Hz). On the 40 m LSB contact, with raw IQ captured at the same time, the audio's 10th-90th percentile spread is now 14.2 dB against the raw signal's 14.7 dB (1.8 dB before), and the audio level follows the raw signal at r = 0.96. *USB, 20 Dec 2026 12:03 UTC:* a 20 m voice signal at 14.2422-14.2446 MHz on the F4JOY KiwiSDR (France), 60 s of raw IQ run through the Listen demodulator at 14.242 MHz USB: the voice band follows the raw signal at r = 0.81 (wrong sideband, LSB on the same IQ: 0.25), audio spread 20.5 dB against the signal's 22.4 dB. That receiver allows one connection per address, so audio and raw IQ could not be captured live at the same time. *Cardputer, 60 s and 30 s:* SAM 5.6% of one core (AM 4.9%), LSB 4.7%, under 10 MB, 57-58 °C, no throttling.
- **SAM-U and SAM-L.** Synchronous AM on one sideband: the PLL locks to the carrier as in SAM, then a complex filter on the derotated signal keeps the upper or lower sideband, so interference on the other side of the carrier (a neighbouring station's sidebands, a heterodyne) is rejected; audio is at SAM's level, 10 ms later. HF only, same lock badge. *Tests:* `tests/listen_dsp.cpp` (a station 10 Hz off the dial with a tone 2.5 kHz on the other side: SAM-U/L keep the station at SAM's level and leave the interferer below 5% of it, while SAM plays it at about 0.4; fails without the sideband filter), `tests/listen_ui.cpp` (V reaches SAM-U, locks; screenshot). *Cardputer, demodulation alone (60 s of synthetic AM IQ, no network):* AM 2.6% of one core, SAM 3.1%, SAM-U 5.6%. *Off air, 2026-12-20 13:25 UTC, KiwiSDR jk1lot (Yokohama), 45 s of raw IQ per station, demodulated on the Mac by the app's ListenDemod:* all synchronous modes locked within 0.3 s. Two stations had a steady whistle visible in the raw IQ on one side of the carrier only (12-14 dB above the mirror frequency); its level above the rest of the audio: 1161 kHz, 999 Hz below: AM 5.3 dB, SAM-U 0.2 dB, SAM-L 7.5 dB; 828 kHz, 2001 Hz above: AM 8.2 dB, SAM-U 10.9 dB, SAM-L 0.6 dB. The opposite-sideband mode removes it, the same-sideband mode keeps it. Not yet listened to on the Cardputer.
- **Acceptance:** test known AM modulation on both sidebands, adjacent-channel rejection, fading, USB/LSB isolation, resampling, gap reset and tuning boundaries. Check the actual receive passband before connecting. Verify both themes, audio, saved recordings and stop behavior. Require on-air and physical resource checks before claiming a receiver is proven. Synchronous AM came after ordinary AM passed those checks.

### 11. Amateur digital modes and bands

**JS8 speeds.** The mode list (**4 Mode** on Home, see Phase 14) has FT8, FT4, JS8, JS8 Slow, JS8 Fast, JS8 Turbo, CW and WSPR; the JS8 tab shows the speed (JS8, JS8 S, JS8 F, JS8 T). Each speed decodes only itself on its own UTC grid: Normal 15 s, Slow 30 s, Fast 10 s, Turbo 6 s. Multi-frame messages join only across consecutive periods of the same speed; a skipped period drops the partial message. Speeds share the JS8 dials, so AUTO and DX Hunter work per speed (about 150 s of slots per band, like Normal). The CLI takes `--mode js8slow|js8fast|js8turbo`. Signal ID still identifies JS8 Normal only; there is no automatic speed detection.

- *Independent reference.* Speed parameters and sync arrays come from upstream JS8Call (a7ff1be: `commons.h`, `JS8Submode.cpp`, `JS8.hpp`), not from the modem under test: samples per symbol 1920/1200/600/3840, start delay 500/200/100/500 ms, periods 15/10/6/30 s; Normal keeps the original Costas arrays, the other speeds use the modified ones (`0625341`, `1502364`, `2506413`). The test rebuilds the independent WO7I tone vector with each speed's sync blocks and synthesizes it with its own FSK modulator; all four speeds decode `WO7I: ND7M HEARTBEAT SNR +11`. The Normal decoder rejects Fast and Turbo audio in its slot, and the Slow decoder rejects Normal audio in a 30 s slot. Multi-frame assembly per speed uses modem-generated frames (not independent).
- *Live.* On the Cardputer through the production session path: JS8 Fast on 7.078 MHz ran six 10 s slots (about 8% of one core, 67 MiB) and JS8 Normal five slots, with no traffic on air at the time; 40 m FT8 on the same receiver decoded normally. *Off air, 2026-12-20 15:37-15:50 UTC, CLI `zerodx kiwi` on public KiwiSDRs, one connection each:* JS8 Slow on 7.078 MHz (dl4eeckiwi, northern Germany, 24 slots) decoded 3 messages, 9A3SWO's signal reports for YO3FVR, F4LPU and PD1KEJ, the same stations heard at normal speed meanwhile (f4joy, France: 18 messages in 48 slots; 23175, New York, 20 m: 1). Fast (72 slots) and Turbo (120 slots) gave nothing on 20 m (g3sdh, 82.69.125.202) or 40 m (hb9cwk, 21952): inconclusive, those speeds are rarely used.

**Manual bands, not AUTO.** **5 Band** on Home now continues past the AUTO bands into 60 m, 6 m and 2 m dials. They are never added to AUTO or DX Hunter until each passes live reception and Cardputer load checks.

| Mode | 60 m | 6 m | 2 m |
| --- | --- | --- | --- |
| FT8 | 5.357 | 50.313, 50.323 | 144.174 |
| FT4 | — | 50.318 | 144.170 |
| JS8 (all speeds) | none published | 50.318 | 144.178 |
| WSPR | 5.3647 (WRC-15), 5.2872 (national, e.g. UK) | 50.293 (Regions 2/3) | 144.489 |

Sources: WSJT-X 2b9d654 `models/FrequencyList.cpp` (6 m, 2 m; WSJT-X ships no 60 m defaults), JS8Call a7ff1be `FrequencyList.cpp` (JS8 on 6 m and 2 m), the [ARRL 60 m FAQ](https://www.arrl.org/60-meter-faq) (since 13 February 2026 US amateurs also have the WRC-15 5351.5–5366.5 kHz segment; FT8 sits on 5357 kHz). No JS8 60 m convention is published (JS8Call only advises 4–8 kHz away from FT8, which does not fit channelized 60 m), so none is offered. Band labels follow the ITU table: 60 m is the WRC-15 segment, so 5.2872 MHz logs without a band; 6 m is 50–52 MHz in Region 1 and 50–54 MHz in Regions 2/3; 2 m is 144–146 / 144–148 MHz.

Coverage is checked against what the receiver really tunes: KiwiSDR stops at 30 MHz, an Airspy HF+ tunes only up to 31 MHz and 60–260 MHz (so 2 m but not 6 m), Airspy One and RTL servers start at 24 MHz, and a plain USB RTL-SDR covers 24–1766 MHz. *Live:* 60 m FT8 on a Minnesota Airspy HF+ at 01:15 local time gave four complete slots without messages (the receiver itself decoded 40 m FT8 normally); the 6 m receivers in Australia did not accept connections. *Live, 20 Dec 2026 11:31-11:36 UTC (pre-dawn US):* 60 m FT8 at 5.357 MHz on three US KiwiSDRs (Kansas, Colorado, Oregon) gave 15, 28 and 29 messages in 16 slots; all three decoded the same contact (AK7W DM42 and KE9BPC EN61) and the same CQs (KB8OTK EN90, N1MGO FN42). 6 m and 2 m remain unconfirmed off air; all three stay manual until AUTO coverage is decided. Oscillator offset matters more on VHF: an RTL dongle 1 ppm off moves 2 m audio by 144 Hz; FT8/FT4 still decode within the passband but set `ppm` in the profile when known.

### 12. LF and MF reception

**Not for navigation.** Beacon matches come from a public list and are display hints only.

**WSPR 2200 m and 630 m.** With **4 Mode** on WSPR, **5 Band** reaches 136.0 kHz and 474.2 kHz dials (WSJT-X 2b9d654 defaults for all regions). Like the Phase 11 bands they are manual only, never in AUTO or DX Hunter. Decoding uses the normal full 120 s WSPR slots; spots log as 2200 m (135.7–137.8 kHz) and 630 m (472–479 kHz). Only receivers that tune there are used: KiwiSDR and Airspy HF+ yes; Airspy One, RTL servers and RTL USB (24 MHz and up) no. Many KiwiSDR antennas are poor below 500 kHz, so an empty slot says little. *Live, desktop CLI, 20 Dec 2026 11:25-11:35 UTC (pre-dawn in North America):* 630 m, two slots each: Minneapolis KiwiSDR 8 spots (WD9EKA EM69, W1IR FN34, K4LY EM85, N4TKW EM96, KG0VL EN32, ...), Montana 3 (VE7JKZ CN88, W7IUV DN07, KE7A EM12), at audio 1.46-1.60 kHz, inside the 475.6-475.8 kHz WSPR window; a Seattle-area and W7PUA's Oregon receiver had none. A first 2200 m run, on three receivers that hear 630 m, had no spots in two slots (inconclusive given how few stations transmit there); the later run below confirmed 2200 m. *2026-12-20 16:28-16:48 UTC, ten slots, CLI `zerodx kiwi --mode wspr --frequency-hz 136000`:* da1vid (Dortmund) decoded PA3GSH JO31 50 dBm at 16:38 (audio 1474.3 Hz) and 16:48 (1546.0 Hz); wspr.live lists exactly those transmissions, at 137474 and 137546 Hz, from about 20 European reporters. Three other KiwiSDRs (g3sdh, hg5acz, 21952) decoded nothing in the same slots; two refused apps or went to monitor mode. The 630 m control (f4joy) had no spots either.

**Longwave and beacons in Listen.** **B Bands** adds two banks after Airband:
- **LW 9k:** 153–279 kHz in 9 kHz AM channels (Region 1 GE75 plan). Few longwave broadcasters remain, so no station is implied.
- **NDB:** 190–535 kHz in 0.5 kHz steps, tuned USB at the carrier so the keyed identification tone (400 Hz in Europe, 1020 Hz mostly in North America) is audible.

**Beacon ID.** While listening or replaying a recording, press **I**. ZeroDX analyses the last 20–60 s of audio (the default 60 s history) in the background:
1. It looks for the strongest steady tone at 360–440 Hz or 970–1070 Hz with 1 Hz resolution (1 s Goertzel blocks) and requires it to be at least 10 dB above the median 300–1500 Hz audio. Otherwise: "No keyed 400 or 1020 Hz tone".
2. It decodes Morse at that pitch with the CW decoder and keeps groups of 1–4 letters or digits. Lone E and T are ignored (noise and long dashes decode as those), but IDs made of them are read: 19 listed beacons are E, T, TT, TE, ET or EE; TT, TE and ET are identifiable. EE (one listed beacon) is not: with only one mark length, its 7 wpm dots read as dashes at about 20 wpm, which gives no ID rather than a wrong one. IDs sent back to back without a word gap are split (`XYZXYZ` is XYZ ×2, `TTTT` is TT ×2, never T ×4). The live CW decoder's hiding of E/T-only words does not apply here.
3. An ID must be read at least twice. Otherwise: "Tone heard, ID not read twice".
4. The ID is matched against `assets/ndb.tsv`: same ident, within 1 kHz of the dial, nearest to the receiver first when its location is known. Up to two "Likely" lines are shown, never a definite station.

The list is built by `tools/ndb_data.py` from OurAirports `navaids.csv` (public domain): NDB and NDB-DME entries, 6,742 beacons, 265 KB. Beacons close and move; a match is a hint.

*Tests:* synthetic keyed IDs at 400 and 1020 Hz in noise (with long dashes, alphanumeric IDs, back-to-back IDs), one ID heard once (rejected) and plain noise (no tone). The UI test replays a recorded NDB WAV in Listen and checks the tone, ID, list match and Esc. *Live, desktop CLI through KiwiSDR, 60 s each, 19 December 2026:*

| Receiver | Beacon | Result |
| --- | --- | --- |
| Crowthorne, UK | WOD 352 kHz (10 km) | WOD ×7, 402 Hz, +22.6 dB |
| Amherst NH, US | AS 359 kHz (0 km) | 1016 Hz tone, +13.6 dB, Morse unreadable: no ID |
| Crowthorne, UK | BLK 328 kHz | no tone (weak 393 Hz line, Morse unreadable even at that pitch) |
| Amersham, UK | CHT 277 kHz | no tone |
| Heppen, BE | ONT 431 kHz | no tone |
| Apex NC, US | RD 382 kHz | no tone |

One correct ID, no false IDs.

*1020 Hz off air and the slow keying reader (20 Dec 2026, 11:17 UTC).* Of 14 listed US/Canadian beacons within 13 km of a central or western KiwiSDR, 12 showed no carrier (many US NDBs have been decommissioned; the list keeps them) and two did: AW 382 kHz near Seattle (18.6 dB) and NA 337 kHz in Orange County (15 dB; that receiver refuses apps, see Phase 16). On AW the tone was found (1022 Hz, +18 dB) but the CW decoder read `E E E ...` and, on a synthetic copy of its timing, even a wrong ID (TE): at 20 ms resolution its keying is plain (140 ms dots, 380 ms dashes, 120 ms gaps inside a letter, 340 ms between letters, AW every 6 s), but the decoder learns its speed from noise blips and split each element into its own letter. Beacon ID now reads the keying itself first: the tone level in 20 ms steps, hysteresis between noise floor and tone, blips and dropouts up to 40 ms removed, dot length learned from the beacon's own marks (two clusters, dashes at least twice as long), gaps under 1.8 dots inside a letter, under 5 dots between letters. Marks of a single length (TT, EE) are left to the CW decoder as before. The real AW capture now gives **AW ×9** (one capture, one receiver). A false-positive control then found an older fault: a steady, unkeyed 1022 Hz tone fading in noise made the CW decoder repeat a false **TE**. The reader now also decides whether the tone is keyed at all: at least 4 marks under 1.5 s, and at least 65% of them within 35% of a dot or dash length (weak keyed AW in noise: 0.79-0.88; the steady fading tone: 0.50). A tone that is not keyed reports the tone without an ID and never reaches the CW decoder. Re-check with the final code, same receiver, 12:15 UTC: **AW ×8**, tone 1022 Hz +18 dB; a quiet frequency (512.25 kHz): no tone, no ID. `tests/ndb.cpp` replays AW's measured timing at its signal level over three noise seeds (the CW decoder alone fails it) and the steady fading tone (no ID; it gives TE without the keyed check). On the Cardputer one check of that 58 s capture took 3.1 s of one core and 0.4 MB (measured before the keyed check, which only counts the marks).

*Gate controls, same Crowthorne receiver and session, 60 s each:* WOD at 352.000 kHz gave WOD ×8 at +22.7 dB; half a channel off (352.250 kHz) and a quiet frequency (512.250 kHz) gave no tone, with the strongest 400/1020 Hz-window bins only 1.1–1.8 dB above the median, well below the 10 dB gate. On the Cardputer one check of 60 s of audio takes 3.1 s of one core in the background (six captures, 60 °C, no throttling); with the keying reader, 3.1 s and 0.4 MB (see above).

### 13. Live VHF/UHF analog

**Using it.** In Listen, **D** takes any frequency from 0.1–30 MHz or 25–1000 MHz in Hz and picks the matching bank and mode; **B Bands** lists the new banks after NDB. **V** cycles only the modes offered at the dial: AM/USB/LSB/SAM/SAM-U/SAM-L on HF, plus NFM from 25 MHz (CB, 10 m); NFM on VHF/UHF; NFM or WFM on 64–108 MHz; AM only on the 118–137 MHz airband. **W** switches NFM between a 12.5 kHz channel (±2.5 kHz deviation) and a 25 kHz channel (±5 kHz). **L** (softkey *Sq off/Sq on*) toggles the NFM squelch without reconnecting. The bottom line shows *Squelch open/closed/off* for NFM and the RDS station name and PI for broadcast FM. **E** adds 12.5, 25 and 100 kHz manual steps.

| Bank | Range | Raster | Mode | Notes |
| --- | --- | --- | --- | --- |
| FM bcast | 87.5–108 MHz | 100 kHz | WFM | ITU-R BS.412 |
| FM Japan | 76–95 MHz | 100 kHz | WFM | |
| Marine VHF | 156.025–157.425, 160.625–162.025 MHz | channels | NFM 25 kHz | ITU RR Appendix 18: CH 16 initial; duplex channels as *ship*/*coast*; CH 70 DSC; AIS 1/2 |
| PMR446 | 446.00625–446.19375 MHz | 12.5 kHz | NFM 12.5 kHz | CH 1–16 (ECC/DEC/(15)05) |
| 2m FM R1 / 70cm FM R1 | 144–146 / 430–440 MHz | 12.5 kHz | NFM 25 kHz | calling 145.500 / 433.500 |
| 2m FM R2/3 / 70cm FM R2/3 | 144–148 / 420–450 MHz | 5 kHz | NFM 25 kHz | initial 146.520 / 446.000 (US simplex); other Region 3 calling channels vary |
| 10m FM | 29.51–29.70 MHz | 10 kHz | NFM 25 kHz | 29.600 simplex |
| NOAA WX | 162.400–162.550 MHz | 25 kHz | NFM 25 kHz | US/Canada |
| Airband 8.33 | 118–136.992 MHz | 8.33 kHz carriers | AM | ICAO channel names (132.005, .010, .015) |

Amateur repeaters on 12.5 kHz rasters often still use 5 kHz deviation, so those banks start with the 25 kHz filter; PMR446 starts at 12.5 kHz.

**Receivers.** FM needs more than the 12 kHz listening channel: NFM asks a SpyServer for at least 24 kS/s and broadcast FM for 240 kS/s (the RDS subcarrier is at 57 kHz); RTL sources must already run at that rate, and stream at least 960 kS/s for broadcast FM. KiwiSDR IQ (12 kHz) is never offered for FM; it stays available for 10 m AM/SSB. An RTL USB or rtl_tcp receiver is tuned a quarter of its rate (at most 100 kHz) above an NFM channel and shifted back digitally, so its DC spike cannot hold the squelch open, and 250 kHz above a broadcast station, whose RDS is lost on the center; an FC0013 gets 5.8 dB there unless the receiver sets a gain. AM, SSB and the digital sessions are tuned a quarter of the rate (at most 100 kHz) beside the dial too, except HFDL, which takes centered IQ. SpyServer tunes digitally itself.

**DSP** (`core/listen_dsp.cpp`, shared RDS and filters in `core/fm.{hpp,cpp}`, also used by Radio Lab). FM runs at the source rate, not through the 12 kHz channel:
- *NFM:* 4-pole channel filter at half the RF bandwidth, decimation to about 48 kHz, discriminator, 750 µs de-emphasis (TIA-603; ETSI land mobile and marine use the same 6 dB/octave pre-emphasis), 3 kHz audio low-pass and a 4th-order 300 Hz high-pass, which takes CTCSS tones about 40 dB down.
- *Squelch:* RMS of the discriminator output above 4 kHz (4th-order high-pass, 20 ms average) relative to half the channel bandwidth. Opens below 0.28 within about 20 ms, closes above 0.40 after 250 ms. It starts closed.
- *WFM:* decimation to about 240 kHz (channel filter only when decimating), discriminator, RDS from the multiplex (PI and the programme service name once all four segments agree), 50 µs de-emphasis (75 µs for receivers in ITU Region 2) and 4 kHz mono audio.

**Squelch qualification** (19 December 2026, 20–30 s per frequency through public SpyServers):

| Receiver | Frequency | Level min | p10 / p50 / p90 |
| --- | --- | --- | --- |
| RTL-SDR, Maryland | 163.000 empty (12.5k filter) | 0.49 | 0.51 / 0.53 / 0.56 |
| RTL-SDR, Maryland | 162.425 empty | — | 0.46 / 0.51 / 0.53 |
| RTL-SDR, Minnesota | 163.000 empty | 0.56 | 0.59 / 0.61 / 0.63 |
| Airspy One, Eifel | 163.000 empty (25k / 12.5k) | 0.58 / 0.59 | 0.60–0.62 / 0.62–0.65 / 0.64–0.68 |
| RTL-SDR, Maryland | NOAA 162.400 (weak) | 0.16 | 0.18 / 0.21 / 0.24 |
| RTL-SDR, Minnesota | NOAA 162.550 | 0.12 | 0.13 / 0.14 / 0.15 |

Real speech has energy above 4 kHz, so voice reads 0.12–0.24 even on a good signal (a synthetic 1 kHz tone reads near zero). The first threshold, 0.12 from synthetic signals alone, barely opened on real weather broadcasts and was raised. No empty channel read below 0.49, 4.8 dB above the opening level.

*Tests:* `tests/listen_fm.cpp` (synthetic IQ): NFM audio level at 24–300 kS/s, CTCSS rejection (41 dB), a neighbour 25 kHz away and 20 dB stronger (its tone ends 92 dB below the wanted audio: channel filter plus FM capture), squelch versus carrier-to-noise (closed at 0 dB, open from 6 dB), lost packets start a new segment, WFM at 48 kS/s refused, the DC-spike offset tuning, and RDS through the live path at 250k/312.5k/1.024M using the NRSC-4-A check words from the Radio Lab test. `tests/fm_ui.cpp` drives Listen through a local rtl_tcp server: dial entry into Marine VHF CH 16, squelch opening, **L**, channel stepping to an empty channel (squelch closes), broadcast FM showing PS ZERODXFM, **V** cycling, a WFM memory, and KiwiSDR excluded from FM but kept for 10 m AM. `tests/listen_bands.cpp` checks the marine, PMR446 and 8.33 kHz names and stepping.

*Live:* broadcast FM through an Airspy One (Eifel, 312.5 kS/s) decoded RDS **WDR 2** (PI D392) on 100.8 MHz and **Qmusic** (PI 83C8) on 97.6 MHz within 12 s. On the Cardputer, 30 s each: WFM with RDS used 21% of one core, NFM (NOAA, RTL SpyServer at 37.5 kS/s) 4% with the squelch open throughout; 57–58 °C, no throttling. On the Cardputer itself (0.20.2, 20 Dec 2026): a Thessaloniki RTL SpyServer on 104.0 MHz gave PI 1066 after 27 s and followed its scrolling PS (YAMIN, BENE, FEAT. MC, KAJAZZ -, ODISSE) for the rest of 40 s; 58 °C, no throttling. Three other servers gave audio but no RDS in 40 s (Washington 103.5 MHz, Madrid 93.9 MHz at half the audio rate, Stockholm 99.3 MHz on the desktop). Scrolling names can show mixed segments, since the four agreeing segments may span two texts. The PS now shows the RDS characters that equal ASCII (& [ ] etc.) instead of escapes; $ ^ ` and bytes above 0x7D stay escaped. *First real dongle on the Cardputer, 2026-12-24 (RTL2838 0bda:2838, FC0013 tuner, on a USB hub):* 0.20.19 failed with *device busy (another application or kernel driver)* because Linux had claimed it as a DVB-T tuner (`dvb_usb_rtl28xxu`). The bundled librtlsdr is now built with `DETACH_KERNEL_DRIVER`: it detaches that driver on open and reattaches it on close, without root (udev gives `plugdev` access). A bench on `receive_usb` streamed 1.024 MS/s without sequence gaps in 2 of 2 starts of 5 s; 24 more starts of 2 s at 100, 145 and 433 MHz all streamed, with automatic and manual gain. The very first start was nearly silent (RMS 0.0055); this did not recur. With 0.20.20 the user confirmed the dongle works in the app. *ACARS in the app:* the user heard bursts on 0.20.21 but got no text: tuned on the channel, 131.550 MHz decoded 0 messages in 6 minutes (1 with 10 ppm corrected), 60 kHz beside it 9 (13 with ACARS widened from 4 to 4.5 kHz, which absorbs a 10 ppm error). With the fix, `run_listen` with the app's settings read 54 messages in 7 minutes on the Cardputer, repeats included. *ACARS off air on that dongle, 2026-12-24 09:30-09:40 UTC:* a bench on the Cardputer using `receive_usb` (tuned to 131.500 MHz, so beside every channel, with 10 ppm corrected), `ListenDemod` (AM, 4 kHz) and the ACARS decoder read 46 messages on 131.550 MHz and 25 on 131.450 MHz (9 of them only there) from 15 aircraft, repeats included; 131.725 MHz had none. A 131.650 MHz control read 7 copies of 131.550 messages: strong bursts overload the dongle at automatic gain. The dongle was about 10 ppm off. *Tuner fault seen once:* earlier that day the FC0013 stuck on one frequency and ignored retunes without any driver error, giving plausible but wrong audio; a USB reset did not clear it, replugging did. It recurred during a 206-connection FM scan, when the oscillator calibration (register 0x0e) read 32 at every frequency from 88 to 1000 MHz instead of 9-53; toggling GPIO 1 and 3-6 with a re-initialization did not help. ZeroDX now compares that value at 96 and 110 MHz when it opens an FC0013 and reports *RTL-SDR tuner stuck: replug the dongle*; it caught this real case. It froze again after about 370, 80 and 45 openings; the last run left the kernel TV driver detached, so handing the dongle back is not needed to cause it. 12,000 retunes on one opening did not (22 minutes). What in opening or closing does it is unknown. The radio worker now reuses the open dongle for scans, retuning and station names, releases it after two idle seconds, and checks the tuner before every capture (`rtl-transport`). Live through the core library: an FM scan and 18 naming steps on one opening. This tuner does not lock from about 950 to 1050 MHz. *Scans:* channel-power scans on an RTL-SDR now stream at least 1.024 MS/s; at the 240 kS/s default the FM band took one connection per channel, 300 s on the Cardputer (`scan` test: 3 connections instead of 21); the same scan then took 43 s, and 25 s on one opening. *Broadcast FM:* tuned onto the station (101.8 MHz, gain 0), RDS gave 0 of 77 groups at 240, 960 and 1200 kS/s; with the center 250 kHz away, 77 of 77 (PS `MY`), and recordings of 103.3 and 92.9 MHz decode as `ERA` and `HITZ`. Listen now tunes 250 kHz beside a WFM station and streams 960 kS/s to hold it (`fm-ui`); live on the Cardputer that gave `MY` at 0.9 s even with automatic gain, and `ERA`. In 5 s recordings of 11 stations at automatic gain and four fixed gains, 5.8 dB decoded as many groups or more than automatic on every station and added names on 94.5 (`MIX`), 91.1 (`ASYIK FM`) and 100.1 MHz (`TRAXXfm`); WFM uses it on an FC0013 unless the receiver sets a gain; live, that named 12 of the 18 peaks of one scan. Automatic gain itself varied: about 25% clipping in one run, none in the survey, unexplained. *Other modes on that dongle, 18:20-19:20 local:* airband voice channels active (118.650, 123.725, 132.800 MHz up to 42 dB in scans; six transmissions of 1.5-4 s on 118.650 in 4 minutes; Whisper gave no reliable text, so intelligibility is unproven); AIS bursts at +6 dB on both channels in scans but no message in 6 minutes; APRS 144.390 no message in 3 minutes, under steady local interference that raises the noise there by about 25 dB; marine voice, PMR446 and 433.92 MHz sensors silent. Not yet tested live: rtl_tcp, NFM offset tuning on a dongle (covered by synthetic and UI tests only), PMR446, marine and amateur traffic, the 12.5 kHz filter on a real 12.5 kHz signal.

### 14. Digital modes on Home

**Using it.** On Home, **4 Mode** opens the mode list, grouped: *Weak signal* (FT8, FT4, JS8 and its speeds, CW, WSPR), *Text* (RTTY, PSK31/63/125, NAVTEX, SITOR-B, DSC, NCDXF beacons), *Images* (SSTV, WeatherFax) and *Data links* (APRS, ACARS, HFDL). **4/5** move, **7 Use** selects and returns to Home, where the sixth tab names the data mode. **X** on Home steps through the same order. **5 Band** picks one of the published service channels, shown as RF (*RF / USB*, *RF / NFM*, *RF / AM*); the receiver dial sits below by the decoder's audio offset (NAVTEX/SITOR-B/DSC 1700 Hz, NCDXF 700 Hz, WeatherFax 1900 Hz). **Enter** searches receivers that can tune the channel, exactly as for FT8. `--mode` on the command line takes the same names in lower case (`navtex`, `sitorb`, `weatherfax`, …; `--help` lists them). Listen is audio only again.

The decode page shows text streams (RTTY, PSK, CW-style) as wrapped text, reports (NAVTEX, SITOR-B, DSC, APRS, ACARS, HFDL, NCDXF) one per row with the position and reporting station when the message carries one, and pictures (SSTV, WeatherFax) as they arrive. Every finished or interrupted picture is saved to `images/` as PNG with its receiver, dial and start time. Data modes keep no station log and are not offered to the DX Hunter.

**Changing mode while searching.** On the waterfall or decode page, **A** opens the mode list; **7 Use** restarts in the chosen mode at once. A recording replays again in the new mode. A live search keeps its current receiver first when it can tune the new mode (the band is chosen again), and otherwise ranks receivers as usual; **Esc** returns without change. DX Hunter must be stopped first. A also works after a session failed or finished, and Esc returns to the page it came from.

**CW at the cursor.** The CW decoder listens at the waterfall cursor and follows it live: moving the cursor restarts the decoder at the new pitch (its partial letter and learned speed belonged to the old signal) without reconnecting. Words made only of E and T are not shown; the decoder holds a word until its first other letter. Found live (Heppen KiwiSDR, 7.022 MHz, a contest evening, 180 s): at the old fixed 700 Hz pitch the decoder printed a stream of E and T; 96% of the short blips there coincided with keying of a station at 670 Hz, so they were its leakage through the decoder's 15 ms (about 70 Hz) detector, not noise. The same audio decoded at 670 and 1467 Hz gave real traffic (IT9/DK6XZ, US1UM 5NN 28 TU OK1DM). With the filter, junk at the empty 700 Hz pitch fell from about 120 to 25 characters; the real exchanges kept their text. Stations 30-60 Hz apart still leak into each other: the detector cannot separate them without becoming too slow for fast CW. *Tests:* `core/cw/test.cpp` (E/T-only words dropped, TEST kept), `tests/session.cpp` (a live pitch overrides the candidate's and is followed mid-stream).

**Locked reconnects.** With **L** locked, a receiver that has streamed in this session is reconnected after every drop: at once the first time, then after 5, 10, 20, 40 and 60 s (60 s from then on; a stream that connects again resets the waits). The note shows the reason and the wait. A published session limit (Airspy `maxSessionDuration`) is counted from the first connection to that receiver, so reconnects never extend it; at the limit the search stops. A receiver that never streamed still gets one retry only. **K** ends the waiting. Unlocked searches are unchanged. *Test:* `tests/search.cpp`.

**Restricted SpyServers.** A SpyServer without control lets visitors tune only a window around the owner's frequency, and that window moves with the owner. The public listing can be stale, so ZeroDX takes the window from the server's sync message at each connection and narrows that receiver's range for the rest of the run; ranking then skips dials outside it. Found live: FT8 on 14.074 MHz worked on a Swiss server, then switching to RTTY retuned to 14.080 MHz and the server refused; the search moved on to other receivers, so the switch looked ignored. Now a switch that the current receiver cannot tune says so ("… can't tune RTTY. Finding another receiver"). *Tests:* `tests/spy_switch_ui.cpp` runs the whole sequence against a local restricted SpyServer: FT8 streams on 14.074 MHz, the window is learned from its sync message, **A** to RTTY shows the message and ends with no compatible receiver, and the server is never asked for 14.080 MHz (this test found that the message was cleared at once when the waterfall opened; fixed). `tests/ranking.cpp` (a reported window excludes RTTY at 14.080 MHz but keeps FT8), `tests/spy.py` (the restricted handshake reports 14.060–14.070 MHz before refusing), `tests/data_ui.cpp` switches an RTTY replay to PSK31 on the same recording.

**Search.** Each data mode dwells long enough for its traffic (RTTY/PSK 60 s, APRS/ACARS/HFDL 120 s, NCDXF 180 s, SSTV 300 s, NAVTEX/SITOR-B/DSC/WeatherFax 600 s) and a search gives a mode at least three dwells. A receiver is confirmed only by a report that passed the decoder's integrity checks, a callsign in decoded text, or a picture that kept 16 lines of sync, never by noise.

| Mode | Decoder input | Live status (19 December 2026) |
| --- | --- | --- |
| NCDXF | USB audio | Decoded off air: OH2B on 14.100 via the Heppen KiwiSDR |
| WeatherFax | USB audio, 1900 Hz center | DWD 13882.5 kHz: a chart transmitted during a live session was decoded from that session's audio (two map panels, noisy); a later 20 min session saw no chart start |
| NAVTEX | USB audio, 1700 Hz center | 518 kHz: bulletin headers decoded, no complete bulletin within 25 min |
| SSTV | USB audio | 14.230: only voice during 20 min |
| APRS | NFM, flat 12 kHz | Decoded off air in 0.17 through the same receive path (OK0BBK-2, Czech Airspy One) |
| ACARS | airband AM audio | Decoded off air in 0.17 through the same receive path (N765AN, Portuguese RTL-SDR) |
| RTTY, PSK, SITOR-B, DSC | USB audio | Tested on recordings only |
| HFDL | receiver IQ piped to the bundled `dumphfdl` | Decoded off air on the Cardputer: 8942 kHz (Shannon) via the Heppen KiwiSDR, 3 checked reports in 3 min (flights UAE2, RAM800), 2 with positions |
| RS41, AIS | NFM, flat 48 kHz (built, tested) | Radio Lab only until received off air |
| POCSAG / FLEX, ADS-B, VDL Mode 2, ISM sensors | — | Radio Lab only (privacy, 2 MS/s, external decoder, no live source) |

On the Cardputer, SSTV used 0.6% and WeatherFax 1.2% of one core while receiving (90 s each, Heppen KiwiSDR, no throttling).

**WeatherFax on noisy HF.** Off air at the Heppen KiwiSDR, a third of each phasing line read wrong and no chart was acquired. Phasing edges are now taken from the deviation averaged over 8 samples and must hold 48 samples (4 ms, against a 25 ms phasing pulse); a phasing line may disagree with the pattern on up to 40% of its samples (chart lines measured 65% or more); the line clock is fitted by line number, so a lost edge leaves a gap, and a period from few or scattered edges is pulled toward 120 LPM, weighted by the edges' spread and jitter. The same capture now gives a straight chart.

**HFDL.** The package bundles dumphfdl 1.7.0 and libacars 2.2.3 (built from the tagged releases, `cmake/dumphfdl.cmake`) with the Debian liquid-dsp and libfec libraries in `/usr/lib/zerodx`; dumphfdl finds them through its `$ORIGIN` RPATH, so nothing beyond libraries already on the Cardputer image is needed. ZeroDX uses that copy first, then `dumphfdl` on PATH (desktop). The receiver's IQ (KiwiSDR in IQ mode, SpyServer or RTL, 12 kS/s to 3.2 MS/s) is converted to CU8 and piped in with a fixed argument list and no shell; its JSON output goes through the Radio Lab parser, so only frames with valid checks are shown. A lost packet or rate change restarts the helper on clean input; a helper that exits fails the session with an error instead of ending the app (SIGPIPE blocked on the writing thread). Channels are the ground-station frequencies from dumphfdl's system table.

**Data tap** (`core/listen_dsp.cpp`, `DataTap`). The NFM channel gives data decoders a second output taken before de-emphasis, the 300 Hz high-pass and the squelch: *Flat12* (12 kHz, 5 kHz low-pass) for AFSK, *Flat48* (exactly 48 kHz, 48 kHz ticks) for GMSK/GFSK, which needs at least 48 kS/s from the receiver; receiver selection accounts for that. A lost IQ packet starts a new data segment: the radio worker finishes the decoder (no partial message is reported) and starts another. ACARS reads the normal AM audio. Only APRS reports with an explicit position in the same frame carry coordinates; ACARS text is never read as a position.

*Tests:* `tests/data_ui.cpp` drives Home: **4 Mode** opens the list, APRS is selected, **5 Band** gives 144.390 MHz, and an APRS frame sent as FM from a local rtl_tcp server confirms the receiver with position 47.5000, −122.5000 from N0CALL-12; an RTTY recording from Files decodes *DE DL1ABC*; a short WeatherFax recording shows its picture while arriving and saves the chart to `images/`. `tests/ranking.cpp` checks the published channels (NAVTEX 518/490/4209.5 kHz, DWD 7880 kHz, NCDXF 14.100, SSTV 14.230, APRS 144.800, ACARS 131.725, HFDL 8977 kHz), that every channel pairs only with receivers that cover it, and that 518 kHz survives the amateur-band filter. `tests/hf_hfdl.cpp` runs a stand-in `dumphfdl`: arguments, CU8 byte count, report delivery, a missing helper, and a helper that exits without reading. `tests/hf_fax.cpp` acquires a chart under noise the previous rules failed on (from level 6000; tested at 12000) and checks its start and geometry. `tests/listen_fm.cpp` keeps the data tap checks.

### 15. Listen scanners

**Using it.** In Listen, **N** (or softkey *Scan* in the band list) scans the current bank. What it does depends on the bank:

| Bank | Scan | Result |
| --- | --- | --- |
| HF AM (MW, SW, LW, CB, …) | AM carrier levels, as before | Carriers with schedule hints |
| FM bcast, FM Japan | Channel power, then each station tuned in WFM for its RDS name (strongest first, up to 10 s each) | Stations with their RDS names |
| NFM banks (Marine VHF, PMR446, 2 m/70 cm, NOAA WX, 10 m FM) and VHF AM (Airband, Airband 8.33) | Channel power, sweeping again and again | Activity log: channel, level, times heard, last heard |

Channel-power scans need wideband IQ, so they use SpyServer or RTL receivers, never KiwiSDR; SpyServers are asked for 1 MS/s or their advertised bandwidth. A channel counts when its mean power over the central 100 kHz (broadcast) or most of the channel (NFM/AM) is 8 dB above the noise floor, taken as the 10th percentile of all bins of the window, which holds while most channels are busy. Broadcast stations are the local peaks: a strong station also lifts the channels 100 kHz either side.

The activity scanner stops on the strongest active channel and plays it. NFM: sweeping resumes after the squelch has been closed for 3 s; **Space** (softkey *Skip*) resumes at once. A hold whose squelch opened for less than 1 s in total (interference, data bursts such as AIS) is a miss; after two misses in a row the channel is shown as *no speech* and no longer stops the scan, while still being logged. AM has no squelch: each hold lasts 8 s. If the receiver drops the session after a sweep has worked, the scanner reconnects, up to three failures in a row. **Enter** listens to the selected entry, **K** stops, **N** scans again.

*Threshold, off air* (public SpyServers, 19 December 2026): channels without a transmission measured at most 3.9 dB (FM band, Scotland RTL), 3.1 dB (marine VHF, Portugal RTL) and 0.7 dB (PMR446 and 2 m, Eifel Airspy One); 48 FM stations in Scotland stood at 8 dB or more.

*Live, through the app code on a desktop:* FM broadcast on a Scottish RTL SpyServer found 47 stations in one 109 s sweep and named 14 from RDS (BBC Radio 1–4, BBC Scotland, ClydeAyr, Classic, 3TFM); every named station was at 14.9 dB or more, which is why naming now goes strongest first. Marine VHF activity on the same receiver (Firth of Clyde) met a drifting interferer across 156.600–156.775 MHz at 8–10 dB: 37 holds in 6 minutes before the lockout, 13 after it (two per interference channel), 30 sweeps, no session lost; no speech was transmitted in either window, so holding on real traffic is verified only with the synthetic test.

*Tests:* `tests/scanner_ui.cpp` runs a local rtl_tcp receiver at 2.4 MS/s: two broadcast stations with RDS are found exactly once each and both named, **Enter** tunes the first in WFM; a 4 s NFM transmission on PMR446 channel 3 is logged and held with the squelch open, and sweeping resumes after it; constant interference on channel 5 is held twice without speech, locked out, still logged, and sweeps continue. `tests/scan_ui.cpp` keeps the HF AM carrier scan.

### 16. Public KiwiSDRs and country filter

**Using it.** Besides the Airspy directory, ZeroDX now reads the public KiwiSDR list, so automatic search, Listen and the scanners can use any public KiwiSDR with a free channel. On the Receivers page (**6 Source** on Home) the top line counts both, e.g. *50 Airspy   741 KiwiSDR*. **5 Country** opens the country list: *All countries*, then every country with public receivers, most first, with the count. **7 Use** keeps only that country's public Airspy and KiwiSDR receivers everywhere (Receivers page, automatic search, Listen, scans); saved receivers (`receivers.json`) and USB dongles are never hidden. Home shows the choice next to the policy (*Automatic  DE*); it is kept across restarts. **U** still updates the directories.

**Sources.** kiwisdr.com/public itself is behind a browser click-through, so ZeroDX reads the list it publishes for map makers, `kiwisdr_com.js` from rx.skywavelinux.com over HTTPS, or from rx.linkfanel.net when that fails. Only active, online receivers with a free channel and a public `http://` host are used; names keep printable ASCII with accented Latin letters reduced to their base letter, since the font has no other glyphs. The list is cached in `kiwi.json` (consumed fields only) and, like `airspy.json`, shown as unavailable when a refresh fails.

**Receivers that refuse apps.** KiwiSDR firmware (`support/stats.cpp`) decides 10 s into a connection whether the client is a web browser: an IP that has fetched fewer than 3 web files is a "non-Kiwi app". When more apps are connected than the owner allows (`ext_api_nchans`, often 0) it sends `too_busy=<that limit>` and closes; its own reference client `kiwirecorder` is cut the same way. On 20 Dec 2026, of about 25 KiwiSDR sites tried, four sent the logged `too_busy` 9-10 s into a stream and closed (Chichester UK, Melbourne AU, then with the new message Marsangy FR and Isère FR), and one more (Orange County US) showed the same drop at 9 s without the message being logged. ZeroDX respects it and never imitates a browser: a `too_busy` after streaming started reports *Receiver refuses app connections (owner setting)* (or *its N app channels are in use*) instead of *busy*, and a locked digital search does not reconnect to that receiver (it would only be cut again every 10 s). For the rest of the session (in memory only, since owners change settings) Automatic choices in Listen skip a receiver that refused (tested), and so does an unlocked digital search, which, like Listen, moves on when the refusal arrives: to an untried receiver, else back to one it tried earlier (tested in `search` and `listen-refusal-ui`, both failing without it; the skip on a new start is tested too: ranking already excludes any failed receiver for 60 s, so the test restarts after that cooldown with the other receiver unreachable and requires no second connection to the refusing one; it fails without the filter), and Automatic Listen moves on to the next receiver when the refusal arrives mid-stream; a receiver the operator chose is still used and reports the refusal. Multi uses SpyServer and RTL sources only, so it never meets this. *Test:* `tests/listen_refusal.py` (a refusing and a streaming fake KiwiSDR: Automatic moves on, a second start skips the refusing one, a chosen one reports and stays; fails without either change). A receiver behind the KiwiSDR proxy that is offline reports *KiwiSDR is offline* instead of *redirected more than 3 times*. *Tests:* `tests/kiwi.py` (app refusal mid-stream, offline proxy), `tests/search.cpp` (no reconnect after a refusal).

**Country** comes from the antenna position, not from the free-text location: a bundled map, `countries.bin` (235 KB), built by `tools/countries_data.py` from Natural Earth 1:50m admin-0 countries (public domain, commit pinned in the file), 236 countries including microstates. A position on land gets that country; within 30 km of a border at sea (piers, coastal antennas, small islands) the nearest country; otherwise none, and such receivers show only under *All countries*. Of the KiwiSDR list on 19 December 2026, 741 of 828 entries were usable and 740 had a position; 225 of 231 online Airspy servers report one.

*Measured on the Cardputer:* the map loads in 50 ms and takes 2.6 MB; fetching the directories took 1.8 s (Airspy) and 2.2 s (KiwiSDR) over Wi-Fi; giving 789 receivers their country took 55 ms on the background thread.

*Live, desktop:* 791 public receivers in 56 countries (US 212, DE 102, GB 82, AU 40, CH 33, …); choosing Germany left 102 (97 KiwiSDR, 5 Airspy) and an FT8 search then used a German receiver.

*Tests:* `tests/directory.cpp` parses a published-style list (trailing comma, emoji and accented names, default port, IPv6, (0, 0) positions) and rejects full, offline, inactive, private, `https`, malformed and duplicate entries; a failed refresh returns the cached list as unavailable. `tests/country.cpp` checks real antenna sites (Rotorua NZ, Basel CH against Weil am Rhein DE, Strasbourg FR against Kehl DE, Singapore, Valletta, Honolulu, an Oostende pier BE through the 30 km rule, open Atlantic none), the catalogue and broken files.

### 17. Live digital voice — planned

Start with clear DMR, D-STAR and M17. Evaluate YSF speech, dPMR, NXDN48/96 and P25 Phase 1/2 separately. Verify slot isolation, codec licensing, CPU and audio. Keep trunk following separate until control/traffic synchronization is proven. No protected speech decoding.

### 18. Advanced reception — planned

Evaluate amateur satellite APRS/SSTV with current orbital data and Doppler correction, FT8 special traffic, MSK144 and Q65. Retain an explicit unknown result for ambiguous signals. Analog television remains separate wideband research, not a feature commitment.
