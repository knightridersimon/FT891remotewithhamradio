#!/usr/bin/env bash
# Builds and runs the denoise chain on AlmaLinux 9 (or any RPM-based, or
# Debian-based, Linux with a compiler), and prints what changed in numbers.
#
#   ./run.sh                       # synthesises a test signal and runs it
#   ./run.sh recording.wav         # runs your recording through it
#   ./run.sh recording.wav out.wav --model cw --buffer 15
#
# Needs: gcc, gcc-c++, cmake, and wasm-micro-runtime. The runtime is cloned
# here unless WAMR_DIR points at a checkout already on the machine, and unless
# the system already has one (dnf install wasm-micro-runtime-devel, EPEL).
#
# The recording must be mono, 16-bit, 48 kHz — what the radio's USB codec
# gives. Anything else is rejected with the reason.
set -euo pipefail
cd "$(dirname "$0")"

WAMR_TAG="WAMR-2.4.6"
BUILD="build"

say() { printf '\n=== %s\n' "$*"; }

say "toolchain"
if ! command -v cmake >/dev/null || ! command -v g++ >/dev/null; then
    echo "installing gcc, gcc-c++, cmake..."
    sudo dnf install -y gcc gcc-c++ cmake make git
fi
cmake --version | head -1
g++ --version | head -1

say "wasm-micro-runtime"
if [ -n "${WAMR_DIR:-}" ]; then
    echo "using WAMR_DIR=$WAMR_DIR"
elif pkg-config --exists wasm-micro-runtime 2>/dev/null; then
    echo "using the system wasm-micro-runtime"
    WAMR_DIR=""
else
    if [ ! -d ".wamr" ]; then
        echo "cloning $WAMR_TAG (about 40 MB; if this stalls, GitHub is the problem)"
        git clone --depth 1 --branch "$WAMR_TAG" \
            https://github.com/bytecodealliance/wasm-micro-runtime.git .wamr \
            || { echo "clone failed: pass WAMR_DIR=<local checkout> instead"; exit 1; }
    fi
    WAMR_DIR="$(pwd)/.wamr"
fi

say "build"
cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DWAMR_DIR="$WAMR_DIR"
cmake --build "$BUILD" -j "$(nproc)"

say "module"
sha256sum ../../common/denoise/wasm/denoise.wasm

IN_WAV="${1:-test-signal.wav}"
OUT_WAV="${2:-denoised.wav}"
shift 2 2>/dev/null || true

if [ ! -f "$IN_WAV" ]; then
    say "no recording given: synthesising $IN_WAV (keyed 700 Hz tones, noise at -20 dB)"
    python3 - "$IN_WAV" <<'PY'
import math, random, struct, sys, wave
rate, seconds = 48000, 20
random.seed(1)
frames = bytearray()
for n in range(rate * seconds):
    t = n / rate
    keyed = (t % 2.0) < 0.25                      # dahs, 250 ms on
    tone = 0.25 * math.sin(2 * math.pi * 700 * t) if keyed else 0.0
    noise = 0.10 * random.uniform(-1.0, 1.0)      # white noise, about -20 dB
    v = max(-1.0, min(1.0, tone + noise))
    frames += struct.pack('<h', int(v * 32767))
with wave.open(sys.argv[1], 'wb') as w:
    w.setnchannels(1); w.setsampwidth(2); w.setframerate(rate)
    w.writeframes(bytes(frames))
PY
fi

say "denoise (voice model)"
"./$BUILD/ft891-denisetest" "$IN_WAV" "$OUT_WAV" --model voice "$@"

say "same file, denoise off, for the difference"
"./$BUILD/ft891-denisetest" "$IN_WAV" "bypass.wav" --bypass "$@" || true

say "done"
ls -l "$IN_WAV" "$OUT_WAV" bypass.wav 2>/dev/null || true
echo
echo "Ask yourself the only question that matters: in $OUT_WAV, are the"
echo "words (or the keying) still there, and is the hiss gone?"
