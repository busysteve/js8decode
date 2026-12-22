# js8decode

A lightweight, headless, receive-only command-line JS8Call decoder that captures audio directly from **PulseAudio** (or offline WAV files) and prints decoded JS8 frames to **stdout**.

Built directly from the C++20 JS8 DSP, LDPC, and Varicode/JSC engine in [js8call/js8call](https://github.com/js8call/js8call), with zero GUI, no QtWidgets/QtMultimedia, no Hamlib, and no transmit paths.

## Features

- **Direct PulseAudio capture** (`libpulse` / `libpulse-simple`) with source enumeration (`-L`), 48 kHz -> 12 kHz 49-tap FIR decimation (matching JS8Call's `Detector`), or native 12 kHz capture, plus mono/left/right/mix channel selection.
- **All JS8 submodes**: Normal (`A`, 15s), Fast (`B`, 10s), Turbo (`C`, 6s), Slow (`E`, 30s), and Ultra (`I`, 4s), with simultaneous multi-submode decoding enabled by default (`A,B,C,E`).
- **Manual timing offset override (`-t` / `--time-offset`)**: Shift the internal JS8 UTC clock by milliseconds or seconds (e.g. `-t -1200`, `-t +1.5s`) to compensate for local clock drift or off-sync stations.
- **Timing offset auto-detect (`-a` / `--auto-sync`)**: Sliding 1-second decode pass that detects signal timing phase relative to cycle boundaries, computes the shortest modular offset in `(-period/2, +period/2]`, smooths with a Modified Moving Average (MMA), and rotates the 60-second sample ring buffer automatically—with optional auto-lock stop (`--auto-sync-stop N`), timeout (`--auto-sync-timeout SEC`), and drift clamp (`--auto-sync-max-drift MS`).
- **Multiple stdout output formats**:
  - `text` (default): Human-readable, line-buffered output suitable for terminals and log files
  - `json`: NDJSON (one JSON object per line, flushed immediately) for piping to `jq`, scripts, or telemetry pipelines
  - `alltxt`: JS8Call `ALL.TXT`-compatible format
  - `raw`: Raw 12-character JS8 frame + 3-bit flags
- **Optional multi-frame message reassembly** (`--reassemble`, `--reassemble-only`), duplicate suppression, passband filtering (`--freq-min` / `--freq-max`), priority frequency (`--freq-focus`), SNR filtering (`--min-snr`), and optional RF frequency display (`--dial-freq`).
- **Offline WAV decoding** (`--wav <file>`) for testing and replay (16-bit PCM, 12 kHz or 48 kHz, mono or stereo).

## Dependencies

- C++20 compiler (`g++` or `clang++`)
- CMake >= 3.16
- Qt6 Core (`Qt6Core` only — headless, no GUI modules)
- FFTW3 single-precision (`fftw3f`)
- Boost headers (`boost/crc.hpp`, `boost/math/ccmath/round.hpp`, `boost/multi_index_container.hpp`)
- PulseAudio client libraries (`libpulse`, `libpulse-simple`)

*(Eigen and CRCpp headers are vendored in `vendor/` from upstream JS8Call.)*

## Building

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

Optional install (to `/usr/local/bin/js8decode`):

```bash
sudo cmake --install build
```

## Usage

### List PulseAudio input sources

```bash
./build/js8decode -L
```

### Listen on default PulseAudio input (all standard submodes: Normal, Fast, Turbo, Slow)

```bash
./build/js8decode
```

### Select a specific PulseAudio source, passband, and submodes

```bash
./build/js8decode \
  -d alsa_input.usb-Burr-Brown_from_TI_USB_Audio_CODEC-00.analog-stereo \
  -c left \
  -m normal,slow \
  --freq-min 500 --freq-max 2500
```

### Manual timing offset override

Shift the internal clock forward by 1.25 seconds (`+1250 ms`) or backward by 800 ms:

```bash
./build/js8decode -t +1.25s
./build/js8decode -t -800
```

### Automatic timing offset detection (Auto-Sync)

Continuously auto-detect and track timing offset from incoming signals:

```bash
./build/js8decode --auto-sync
```

Auto-detect and lock onto the offset after 3 decoded signals, then return to standard low-CPU cycle-aligned decoding:

```bash
./build/js8decode --auto-sync --auto-sync-stop 3
```

### JSON output for piping / automation

```bash
./build/js8decode -f json --dial-freq 7078000 --reassemble | jq .
```

### Offline WAV decoding (testing / replay)

```bash
./build/js8decode --wav tests/A_2_9.wav -m normal
./build/js8decode --wav tests/A_2_1.wav -m normal --auto-sync
```

## CLI Options Reference

| Option | Description |
| --- | --- |
| `-d, --device <source>` | PulseAudio source name (default: system default) |
| `-L, --list-devices` | List available PulseAudio input sources and exit |
| `-r, --rate <hz>` | PulseAudio capture sample rate: `48000` (default) or `12000` |
| `-c, --channel <mode>` | Audio channel: `mono` (default), `left`, `right`, or `mix` |
| `--wav <file>` | Offline decode from a 16-bit PCM WAV file (12 kHz or 48 kHz) |
| `-m, --mode <modes>` | Comma-separated submodes: `normal`/`A`, `fast`/`B`, `turbo`/`C`, `slow`/`E`, `ultra`/`I`, `all` (default: `all` = A,B,C,E) |
| `--freq-min <hz>` | Minimum audio passband frequency in Hz (default: `0`) |
| `--freq-max <hz>` | Maximum audio passband frequency in Hz (default: `5000`) |
| `--freq-focus <hz>` | Priority audio offset in Hz (default: `1500`) |
| `--dial-freq <hz>` | Radio dial frequency in Hz (adds RF MHz / `rf_freq` to output) |
| `--min-snr <db>` | Minimum SNR threshold in dB |
| `-t, --time-offset <offset>` | Manual timing offset override in ms (`1500`, `-800`, `-500ms`) or seconds (`+1.2s`) |
| `-a, --auto-sync` | Enable timing offset auto-detect (sliding 1s sync + MMA drift lock) |
| `--auto-sync-stop <N>` | Stop auto-sync after locking on `N` decoded signals (`0` = continuous) |
| `--auto-sync-timeout <sec>` | Stop auto-sync after `<sec>` seconds (`0` = no timeout) |
| `--auto-sync-max-drift <ms>` | Clamp auto-detected timing offset to `+/-<ms>` (`0` = `+/-period/2`) |
| `--timing <mode>` | Decode scheduling: `standard` (default) or `sliding` (every 1s) |
| `-f, --format <fmt>` | Output format on stdout: `text` (default), `alltxt`, `json`, `raw` |
| `--reassemble` | Emit reassembled multi-frame messages on completion |
| `--reassemble-only` | Suppress partial frames; emit only complete/reassembled messages |
| `--no-dedupe` | Disable duplicate frame suppression within half a cycle |
| `--hide-low-confidence` | Hide decodes with quality < 0.17 |
| `--sync-stats` | Log sync candidates and decode matches to stderr |
| `-v, --verbose` | Verbose diagnostic output to stderr |
| `-q, --quiet` | Suppress startup/info logs on stderr |
| `-h, --help` | Print usage help and exit |
| `-V, --version` | Print version and exit |

## License & Attribution

Licensed under the GNU General Public License v3.0 (see [COPYING](COPYING)).
Core JS8 DSP, Costas sync, LDPC belief-propagation decoding, Varicode, and JSC compression code are derived from [JS8Call](https://github.com/js8call/js8call) (Copyright © Joe Taylor K1JT, Jordan Sherer KN4CRD, Allan Bazinet W6BAZ, and contributors).
