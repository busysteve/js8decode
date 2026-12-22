#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="${1:-$ROOT_DIR/build/js8decode}"

if [[ ! -x "$BIN" ]]; then
    echo "Error: js8decode binary not found at $BIN" >&2
    exit 1
fi

python3 - "$BIN" "$ROOT_DIR/tests" <<'PY'
import json, os, struct, subprocess, sys, tempfile, time, wave

BIN, TEST_DIR = sys.argv[1], sys.argv[2]

def run(args):
    t0 = time.monotonic()
    p = subprocess.run([BIN] + args, capture_output=True, text=True)
    return p.returncode, p.stdout, p.stderr, time.monotonic() - t0

def read_wav_12k(path):
    with wave.open(path, "rb") as w:
        assert w.getframerate() == 12000 and w.getnchannels() == 1 and w.getsampwidth() == 2
        raw = w.readframes(w.getnframes())
    return list(struct.unpack("<" + "h" * (len(raw) // 2), raw))

def write_wav(path, samples, rate=12000, channels=1):
    with wave.open(path, "wb") as w:
        w.setnchannels(channels)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(struct.pack("<" + "h" * len(samples), *samples))

# 1. Normal mode baseline
rc, out, err, dt = run(["--wav", f"{TEST_DIR}/A_2_5.wav", "-m", "normal", "-q"])
assert rc == 0, err
lines = [l for l in out.strip().splitlines() if l]
assert len(lines) == 5, f"expected 5, got {len(lines)}"
print(f"[PASS] Normal mode (A_2_5.wav): {len(lines)} decodes in {dt:.2f}s")

# 2. Slow mode baseline
rc, out, err, dt = run(["--wav", f"{TEST_DIR}/E_1_1.wav", "-m", "slow", "-q"])
assert rc == 0, err
lines = [l for l in out.strip().splitlines() if l]
assert len(lines) == 1 and "KN4CRD: TEST" in lines[0]
print(f"[PASS] Slow mode (E_1_1.wav): {len(lines)} decode in {dt:.2f}s")

# 3. JSON output + frequency & SNR filtering
rc, out, err, dt = run([
    "--wav", f"{TEST_DIR}/A_2_9.wav", "-m", "normal",
    "-f", "json", "--dial-freq", "7078000",
    "--freq-min", "700", "--freq-max", "1800", "--min-snr", "-15", "-q"
])
assert rc == 0, err
jlines = [json.loads(l) for l in out.strip().splitlines() if l]
assert len(jlines) >= 3
for j in jlines:
    assert 700 <= j["freq"] <= 1800
    assert j["snr"] >= -15
    assert j["rf_freq"] == 7078000 + round(j["freq"])
print(f"[PASS] JSON + passband/SNR filtering: {len(jlines)} valid records")

# 4. Timing offset override (-t) and auto-detect (--auto-sync)
with tempfile.TemporaryDirectory() as td:
    s12 = read_wav_12k(f"{TEST_DIR}/A_2_5.wav")
    shifted = [0] * int(3.5 * 12000) + s12
    wav_shifted = os.path.join(td, "shifted.wav")
    write_wav(wav_shifted, shifted, rate=12000, channels=1)

    rc0, out0, _, _ = run(["--wav", wav_shifted, "-m", "normal", "-q"])
    assert rc0 == 0 and len([l for l in out0.strip().splitlines() if l]) == 0

    rc1, out1, _, _ = run(["--wav", wav_shifted, "-m", "normal", "-t", "-3.5s", "-q"])
    assert rc1 == 0 and len([l for l in out1.strip().splitlines() if l]) == 5
    print("[PASS] Manual timing offset override (-t -3.5s): 5 decodes")

    rc2, out2, err2, _ = run(["--wav", wav_shifted, "-m", "normal", "--auto-sync"])
    assert rc2 == 0 and len([l for l in out2.strip().splitlines() if l]) == 5
    assert "final estimated timing offset: -3" in err2
    print("[PASS] Automatic timing offset detection (--auto-sync): 5 decodes")

    # 5. 48 kHz stereo FIR downsampling & channel selection
    stereo_48 = []
    for i in range(len(s12) - 1):
        a, b = s12[i], s12[i + 1]
        for k in range(4):
            stereo_48.append(int(round(a + (b - a) * (k / 4.0))))
            stereo_48.append(0)
    wav_48 = os.path.join(td, "stereo48.wav")
    write_wav(wav_48, stereo_48, rate=48000, channels=2)

    rcl, outl, _, _ = run(["--wav", wav_48, "-m", "normal", "-c", "left", "-q"])
    rcr, outr, _, _ = run(["--wav", wav_48, "-m", "normal", "-c", "right", "-q"])
    assert rcl == 0 and len([l for l in outl.strip().splitlines() if l]) == 5
    assert rcr == 0 and len([l for l in outr.strip().splitlines() if l]) == 0
    print("[PASS] 48 kHz stereo FIR downsampler & channel selection")

print("All js8decode tests passed.")
PY
