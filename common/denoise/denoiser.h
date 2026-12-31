// HamNoise's neural noise reduction, inside the server's receive path.
//
// HamNoise does its work in the browser: an AudioWorklet resamples 48 kHz down
// to the 9.6 kHz the network wants, hands the core 96-sample hops, mixes each
// denoised hop with the dry signal delayed by the model's look-ahead, resamples
// back and buffers the result to hide the jitter of the audio callback.
//
// This class is that pipeline in C++, so the audio never leaves the process:
// the browser, the virtual cable and their buffers are gone, and what remains
// is the core's own look-ahead plus the buffer the operator chooses. The
// parameters of the web page that still make sense here are kept as they were
// there — on/off, model, gain and buffer — because the client's keys are the
// keys the page had. STRENGTH is the one addition: the core's filtering costs
// some of the low end, and it is the share of the denoised signal in the mix
// that buys it back.
//
// The core is HamNoise's own (see core_abi.h). Without it available() is false
// and process() is a no-op, so a server built without the engine adds neither
// latency nor a pretence of denoising.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "denoisestate.h"
#include "hopresampler.h"

namespace rr {

class Denoiser {
public:
    static constexpr int kCoreRate = 9600;   // the rate the core works at
    static constexpr int kHop      = 96;     // one hop: 10 ms at 9.6 kHz
    static constexpr int kBins     = 193;    // what the core reports spectra in

    Denoiser();

    // Hands HamNoise's module (denoise.wasm) to the runtime, once, before
    // configure(). The server reads it out of its resources, the test program
    // out of a file; the bytes are copied, and the runtime keeps them for the
    // life of the process. Without this call, or with a module it rejects,
    // available() stays false and the audio is passed through untouched.
    bool loadCore(const void *data, size_t size);

    // Called once, when the audio stream opens. Returns false when the core is
    // not there or refused to start; the stream runs untouched then.
    bool configure(int sampleRate);

    bool available() const { return m_available; }
    const DenoiseState &state() const { return m_state; }

    // What the operator asked for: on/off, model, gain, buffer, strength.
    // Values are clamped here, so the echo the client receives is what the
    // server kept.
    void setState(const DenoiseState &s);

    // Forget every buffer: at the end of a transmission, on a reconnect, when
    // the audio devices change. Nothing of the old audio comes back with the
    // first sample.
    void reset();

    // In place, and always exactly `frames` samples: the frame count of the
    // audio path never depends on what the denoiser does.
    void process(int16_t *pcm, size_t frames);

private:
    void setModel(int model);
    void startFade();
    float nextFade();
    void resetStreaming();
    void updatePrime();
    void resetDryDelay();
    float nextDelayedDry(float x);
    void pushCoreSample(float x);
    void pushOutput(float v);
    float nextOutput();
    int  coreProcess(int enabled);
    int  coreLatencyHops() const;

    int  m_rate = 48000;
    bool m_available = false;
    DenoiseState m_state;

    HopResampler m_down;              // 48 kHz -> 9.6 kHz
    HopResampler m_up;                // 9.6 kHz -> 48 kHz
    std::vector<float> m_in;          // one block of the input, as floats
    std::vector<float> m_downOut;
    std::vector<float> m_upOut;

    // The hop the core reads and the one it writes, with its gain output.
    std::vector<float> m_hopIn, m_hopOut, m_hopMix, m_gains;
    int m_hopFill = 0;

    // Dry signal delayed by the core's look-ahead, so that the two sides of
    // the crossfade stay in phase.
    std::vector<float> m_dryRing;
    size_t m_dryPos = 0;
    size_t m_drySamples = 0;

    // What leaves the denoiser. Primed to the buffer the operator chose: the
    // web page buffered 90 ms by default, which is most of the delay this
    // removes.
    std::vector<float> m_outRing;
    size_t m_outRead = 0;
    size_t m_outWrite = 0;
    size_t m_outFill = 0;
    size_t m_prime = 0;
    bool   m_primed = false;
    size_t m_ramp = 1;
    size_t m_rampLeft = 0;
    int    m_fade = 1;
    int    m_fadeLeft = 0;
    // How far the mix has gone towards the denoised signal: it follows the
    // operator's strength a hop at a time, so that the DEFAULT key is not a
    // step in the audio.
    float  m_depth = 1.0f;
    float  m_lastOut = 0.0f;
};

} // namespace rr
