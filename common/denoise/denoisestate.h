// HamNoise's denoise settings, without a byte of Qt.
//
// Denoiser and the core adapter are plain C++: they take audio frames and
// settings, and nothing else. The JSON side — what travels to the client —
// lives in common/protocol.h, so that the pipeline can also be built into a
// test program on a machine that has no Qt at all (see test/denoise).
#pragma once

namespace rr {

// HamNoise's own model numbers and buffer bounds, so that the client's keys
// behave exactly as the ones of the web page did.
constexpr int kDenoiseModelCw    = 0;
constexpr int kDenoiseModelVoice = 1;
constexpr int kDenoiseMinBufferMs  = 15;
constexpr int kDenoiseMaxBufferMs  = 240;
constexpr int kDenoiseBufferStepMs = 15;

struct DenoiseState {
    bool   available = false;   // the neural core was built in
    bool   enabled   = true;    // false: the receive audio passes untouched
    int    model     = kDenoiseModelVoice;
    double gain      = 1.0;     // after the denoiser, 0 to 2
    int    bufferMs  = 30;      // latency the server keeps for it
    // How far the mix goes towards the denoised signal, 0 to 1. The core's own
    // filtering takes some of the low end with the noise; at 1 the mix is the
    // core alone (what this always did), and lower puts a share of the dry
    // audio back — with an equal share of the noise that went with it.
    // -1 only ever comes out of denoiseFromJson: a station older than 0.1.29
    // sends no strength at all, and the client then keeps the one it has
    // rather than putting the slider back where it found it.
    double strength  = 1.0;
    // What the model looks ahead, in ms, beyond the buffer above. The server
    // measures it and reports it; the client never sets it. Zero when the core
    // is not there, since then nothing is delayed.
    int    lookAheadMs = 0;
};

} // namespace rr
