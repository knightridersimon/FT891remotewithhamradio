// HamNoise's denoise, measured outside the server.
//
// This is the whole receive-path chain — the resampler and hop glue of the
// browser worklet, and HamNoise's own denoise.wasm run by wasm-micro-runtime —
// with no Qt, no PortAudio and no radio: it reads a mono 48 kHz 16-bit WAV,
// pushes it through Denoiser in 10 ms frames, writes the result back out, and
// prints what changed in numbers.
//
//   ft891-denisetest recording.wav denoised.wav [options]
//
//     --wasm PATH        the module (default: the one in the tree)
//     --model voice|cw   which network (default voice)
//     --buffer MS        audio kept in hand, 15..240 (default 30)
//     --gain G           output gain, 0..2 (default 1)
//     --frames N         samples per call, default 480 (10 ms)
//     --bypass           denoise off: proves the chain is transparent
//
// Exit codes: 0 done, 2 bad input, 3 the core did not come up (the output is
// then the untouched audio, and the reason is printed).
//
// The two figures that matter are the noise floor (10th percentile of the
// 20 ms frame levels) and the signal level (95th percentile): a denoiser
// should push the first down by a good many dB and leave the second alone.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "denoiser.h"
#include "core_abi.h"

namespace {

constexpr int kRate = 48000;
constexpr int kFrame = 480;          // 10 ms, what the server uses
constexpr int kMeter = 960;          // 20 ms meters

struct Wav {
    int rate = 0;
    int channels = 0;
    std::vector<int16_t> samples;    // channel 0
};

bool readWav(const char *path, Wav &wav, std::string &why)
{
    FILE *f = std::fopen(path, "rb");
    if (!f) { why = "cannot open the file"; return false; }

    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    // static_cast, not size_t(size): that reads as a function declaration,
    // and raw would then be a function rather than the buffer.
    std::vector<unsigned char> raw(static_cast<size_t>(size));
    if (std::fread(raw.data(), 1, raw.size(), f) != raw.size()) {
        std::fclose(f);
        why = "cannot read the file";
        return false;
    }
    std::fclose(f);

    if (raw.size() < 44 || std::memcmp(raw.data(), "RIFF", 4) != 0
        || std::memcmp(raw.data() + 8, "WAVE", 4) != 0) {
        why = "not a RIFF/WAVE file";
        return false;
    }

    size_t pos = 12;
    int bits = 0, format = 0;
    const unsigned char *data = nullptr;
    size_t dataSize = 0;

    while (pos + 8 <= raw.size()) {
        char id[5] = {0};
        std::memcpy(id, raw.data() + pos, 4);
        uint32_t len = 0;
        std::memcpy(&len, raw.data() + pos + 4, 4);
        const size_t body = pos + 8;
        if (body + len > raw.size()) len = uint32_t(raw.size() - body);

        if (std::strcmp(id, "fmt ") == 0 && len >= 16) {
            uint16_t v = 0;
            std::memcpy(&v, raw.data() + body, 2); format = v;
            std::memcpy(&v, raw.data() + body + 2, 2); wav.channels = v;
            uint32_t rate = 0;
            std::memcpy(&rate, raw.data() + body + 4, 4); wav.rate = int(rate);
            std::memcpy(&v, raw.data() + body + 14, 2); bits = v;
        } else if (std::strcmp(id, "data") == 0) {
            data = raw.data() + body;
            dataSize = len;
        }
        pos = body + len + (len & 1);
    }

    if (!data || wav.channels < 1) { why = "no data or fmt chunk"; return false; }
    if (format != 1 || bits != 16) { why = "only 16-bit PCM is read"; return false; }
    if (wav.rate != kRate) {
        why = "the file is " + std::to_string(wav.rate) + " Hz: resample it to 48000";
        return false;
    }

    const size_t frames = dataSize / (size_t(2) * size_t(wav.channels));
    wav.samples.resize(frames);
    for (size_t i = 0; i < frames; ++i) {
        int16_t v = 0;
        std::memcpy(&v, data + i * size_t(2) * size_t(wav.channels), 2);
        wav.samples[i] = v;
    }
    return true;
}

void writeWav(const char *path, const std::vector<int16_t> &samples)
{
    FILE *f = std::fopen(path, "wb");
    if (!f) { std::perror(path); return; }
    const uint32_t dataBytes = uint32_t(samples.size() * 2);
    const uint32_t fmtSize = 16, riffSize = 36 + dataBytes;
    const uint16_t one = 1, ch = 1, align = 2, bits = 16;
    const uint32_t rate = kRate, byteRate = kRate * 2;
    std::fwrite("RIFF", 1, 4, f);
    std::fwrite(&riffSize, 4, 1, f);
    std::fwrite("WAVEfmt ", 1, 8, f);
    std::fwrite(&fmtSize, 4, 1, f);
    std::fwrite(&one, 2, 1, f);
    std::fwrite(&ch, 2, 1, f);
    std::fwrite(&rate, 4, 1, f);
    std::fwrite(&byteRate, 4, 1, f);
    std::fwrite(&align, 2, 1, f);
    std::fwrite(&bits, 2, 1, f);
    std::fwrite("data", 1, 4, f);
    std::fwrite(&dataBytes, 4, 1, f);
    std::fwrite(samples.data(), 2, samples.size(), f);
    std::fclose(f);
}

double rmsDb(const int16_t *s, size_t n)
{
    if (n == 0) return -200.0;
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double v = double(s[i]) / 32768.0;
        sum += v * v;
    }
    const double rms = std::sqrt(sum / double(n));
    return rms > 0.0 ? 20.0 * std::log10(rms) : -200.0;
}

double percentile(const std::vector<double> &in, double p)
{
    if (in.empty()) return -200.0;
    std::vector<double> v = in;
    std::sort(v.begin(), v.end());
    size_t i = size_t(p * double(v.size() - 1));
    if (i >= v.size()) i = v.size() - 1;
    return v[i];
}

struct Meters {
    double floor = -200.0;   // 10th percentile of the 20 ms levels
    double level = -200.0;   // 95th percentile
    double rms = -200.0;
};

Meters meters(const std::vector<int16_t> &s)
{
    Meters m;
    std::vector<double> frames;
    for (size_t i = 0; i + kMeter <= s.size(); i += kMeter)
        frames.push_back(rmsDb(s.data() + i, kMeter));
    m.floor = percentile(frames, 0.10);
    m.level = percentile(frames, 0.95);
    m.rms = rmsDb(s.data(), s.size());
    return m;
}

bool readFile(const char *path, std::vector<unsigned char> &out)
{
    FILE *f = std::fopen(path, "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    out.resize(size_t(size));
    const size_t got = std::fread(out.data(), 1, out.size(), f);
    std::fclose(f);
    return got == out.size();
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 3) {
        std::fprintf(stderr,
            "usage: %s <in.wav> <out.wav> [--wasm PATH] [--model voice|cw]\n"
            "          [--buffer MS] [--gain G] [--frames N] [--bypass]\n", argv[0]);
        return 2;
    }

    const char *inPath = argv[1];
    const char *outPath = argv[2];
    const char *wasmPath = DENOISE_WASM_PATH;
    int model = rr::kDenoiseModelVoice;
    int bufferMs = 30;
    double gain = 1.0;
    int frames = kFrame;
    bool bypass = false;

    for (int i = 3; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--bypass") bypass = true;
        else if (a == "--wasm" && i + 1 < argc) wasmPath = argv[++i];
        else if (a == "--model" && i + 1 < argc)
            model = std::string(argv[++i]) == "cw" ? rr::kDenoiseModelCw
                                                   : rr::kDenoiseModelVoice;
        else if (a == "--buffer" && i + 1 < argc) bufferMs = std::atoi(argv[++i]);
        else if (a == "--gain" && i + 1 < argc) gain = std::atof(argv[++i]);
        else if (a == "--frames" && i + 1 < argc) frames = std::atoi(argv[++i]);
        else { std::fprintf(stderr, "unknown option %s\n", a.c_str()); return 2; }
    }
    if (frames < 96 || frames > 4800) { std::fprintf(stderr, "--frames out of range\n"); return 2; }

    Wav wav;
    std::string why;
    if (!readWav(inPath, wav, why)) {
        std::fprintf(stderr, "%s: %s\n", inPath, why.c_str());
        return 2;
    }
    std::printf("input      %s: %zu samples, %.2f s at %d Hz, %d channel(s)\n",
                inPath, wav.samples.size(), double(wav.samples.size()) / kRate,
                wav.rate, wav.channels);

    rr::Denoiser denoiser;
    std::vector<unsigned char> module;
    if (!readFile(wasmPath, module)) {
        std::fprintf(stderr, "cannot read the module %s\n", wasmPath);
        return 2;
    }
    denoiser.loadCore(module.data(), module.size());

    if (!denoiser.configure(kRate)) {
        std::printf("core       MISSING: %s\n", mptf_core_error());
        std::printf("           %s is written untouched\n", outPath);
        writeWav(outPath, wav.samples);
        return 3;
    }

    std::printf("module     %s: %zu bytes\n", wasmPath, module.size());
    std::printf("core       OK, %d Hz, hop %d, %d bins\n",
                rr::Denoiser::kCoreRate, rr::Denoiser::kHop, rr::Denoiser::kBins);

    rr::DenoiseState state;
    state.available = true;
    state.enabled = !bypass;
    state.model = model;
    state.gain = gain;
    state.bufferMs = bufferMs;
    denoiser.setState(state);

    const int cwHops = cw_mptf_latency_hops();
    const int voiceHops = voice_mptf_latency_hops();
    const int hops = model == rr::kDenoiseModelCw ? cwHops : voiceHops;
    std::printf("settings   model %s, buffer %d ms, gain %.2f, %s\n",
                model == rr::kDenoiseModelCw ? "CW" : "voice", bufferMs, gain,
                bypass ? "BYPASS" : "denoise on");
    std::printf("look-ahead CW %d hops, voice %d hops (one hop = 10 ms)\n",
                cwHops, voiceHops);
    if (!bypass)
        std::printf("latency    about %d ms of buffer plus %d ms of look-ahead\n",
                    std::max(bufferMs, 10), (hops + 1) * 10);

    std::vector<int16_t> out;
    out.reserve(wav.samples.size() + size_t(kRate));

    double worst = 0.0, total = 0.0;
    std::vector<double> costs;
    size_t done = 0;
    std::vector<int16_t> chunk(static_cast<size_t>(frames));

    while (done < wav.samples.size()) {
        const size_t n = std::min<size_t>(size_t(frames), wav.samples.size() - done);
        std::memcpy(chunk.data(), wav.samples.data() + done, n * sizeof(int16_t));

        const auto t0 = std::chrono::steady_clock::now();
        denoiser.process(chunk.data(), n);
        const auto t1 = std::chrono::steady_clock::now();

        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        costs.push_back(ms);
        total += ms;
        worst = std::max(worst, ms);

        out.insert(out.end(), chunk.begin(), chunk.begin() + long(n));
        done += n;
    }

    // Let the buffer and the look-ahead run out, so the last words are not cut.
    const size_t flushFrames = size_t((bufferMs + 100) * kRate / 1000);
    std::fill(chunk.begin(), chunk.end(), int16_t(0));
    size_t flushed = 0;
    while (flushed < flushFrames) {
        const size_t n = std::min<size_t>(size_t(frames), flushFrames - flushed);
        denoiser.process(chunk.data(), n);
        out.insert(out.end(), chunk.begin(), chunk.begin() + long(n));
        flushed += n;
    }

    writeWav(outPath, out);

    std::sort(costs.begin(), costs.end());
    const double p99 = costs.empty() ? 0.0 : costs[size_t(0.99 * double(costs.size() - 1))];
    const double perFrameMs = 1000.0 * double(frames) / kRate;

    const Meters in = meters(wav.samples);
    const Meters o = meters(out);

    std::printf("\n%-12s %10s %10s %9s\n", "", "in dBFS", "out dBFS", "change");
    std::printf("%-12s %10.1f %10.1f %9.1f   noise floor (p10 of 20 ms)\n",
                "floor", in.floor, o.floor, o.floor - in.floor);
    std::printf("%-12s %10.1f %10.1f %9.1f   signal level (p95)\n",
                "level", in.level, o.level, o.level - in.level);
    std::printf("%-12s %10.1f %10.1f %9.1f   overall RMS\n",
                "rms", in.rms, o.rms, o.rms - in.rms);

    std::printf("\nhop cost   avg %.3f ms, p99 %.3f ms, max %.3f ms for %.1f ms of audio"
                " (%.1f%% of real time on this machine)\n",
                total / double(costs.size()), p99, worst, perFrameMs,
                100.0 * (total / double(costs.size())) / perFrameMs);
    std::printf("output     %s: %zu samples\n", outPath, out.size());
    std::printf("\nThe noise floor should fall; the signal level should barely move.\n"
                "Listen to both files: the difference should be noise, not words.\n");
    return 0;
}
