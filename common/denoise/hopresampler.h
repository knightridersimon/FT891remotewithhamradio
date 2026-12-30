// The resampler of HamNoise's denoise worklet, in C++.
//
// The core works on 10 ms hops at 9.6 kHz; the station works at 48 kHz. This
// is the polyphase windowed-sinc filter of denoise-worklet.js: the same phases,
// the same Blackman window, the same normalisation, so that the audio that
// reaches the core is the audio HamNoise's own page would have sent it.
//
// Floats on both sides: the audio of the server is 16-bit, but a round trip
// through int16 in the middle of the band would add noise for nothing, and the
// core takes floats anyway.
#pragma once

#include <vector>

namespace rr {

class HopResampler {
public:
    // radius: half the length of the prototype filter, in input samples —
    // 16 going down (33 taps), 8 going up (17 taps), as in the worklet.
    // maxBlock: the largest number of input samples one process() call gets.
    void init(int fromRate, int toRate, int radius, int maxBlock = 1024);
    void reset();

    bool bypass() const { return m_bypass; }
    int  fromRate() const { return m_from; }
    int  toRate() const { return m_to; }

    // Most samples process() can write for n input samples.
    int maxOut(int n) const
    {
        if (m_bypass) return n;
        return (n * m_to) / m_from + 8;
    }

    // Writes at most outCap samples to out; returns how many were written.
    // Allocate by maxOut(): a shorter buffer loses samples, not time.
    int process(const float *in, int n, float *out, int outCap);

private:
    int    m_from = 48000;
    int    m_to   = 48000;
    int    m_radius = 16;
    int    m_taps = 33;
    int    m_phases = 64;
    double m_step = 1.0;
    double m_pos = 0.0;
    int    m_baseIndex = -16;
    bool   m_bypass = false;

    std::vector<float> m_table;   // m_phases * m_taps
    std::vector<float> m_ring;    // history, power of two
    size_t m_mask = 0;
    long long m_written = 0;
};

} // namespace rr
