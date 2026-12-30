#include "hopresampler.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rr {

static constexpr double kPi = 3.14159265358979323846;

void HopResampler::init(int fromRate, int toRate, int radius, int maxBlock)
{
    m_from   = fromRate > 0 ? fromRate : 48000;
    m_to     = toRate   > 0 ? toRate   : 48000;
    m_radius = radius < 1 ? 1 : radius;
    m_taps   = m_radius * 2 + 1;
    m_step   = double(m_from) / double(m_to);
    m_bypass = (m_from == m_to);
    m_pos    = 0.0;
    m_baseIndex = -m_radius;

    // Large enough for the filter history plus one block of input.
    size_t cap = 256;
    const size_t minCap = size_t(m_taps) * 4 + 512
                          + size_t(maxBlock > 0 ? maxBlock : 0);
    while (cap < minCap) cap <<= 1;
    m_ring.assign(cap, 0.0f);
    m_mask = cap - 1;
    m_written = m_radius;   // leading zeros, so that the first sample is exact

    if (m_bypass) { m_table.clear(); return; }

    const double cutoff = double(std::min(m_from, m_to)) * 0.46;
    const double cutoffNorm = cutoff / double(m_from);

    m_table.assign(size_t(m_phases) * size_t(m_taps), 0.0f);
    for (int p = 0; p < m_phases; ++p) {
        const double frac = double(p) / double(m_phases);
        const size_t base = size_t(p) * size_t(m_taps);
        double weightSum = 0.0;
        for (int k = -m_radius; k <= m_radius; ++k) {
            const double distance = frac - double(k);
            const double absDistance = std::fabs(distance);
            double weight = 0.0;
            if (absDistance <= double(m_radius)) {
                const double sincArg = 2.0 * cutoffNorm * distance;
                const double sinc = std::fabs(sincArg) < 1e-8
                                        ? 1.0
                                        : std::sin(kPi * sincArg) / (kPi * sincArg);
                const double x = absDistance / double(m_radius);
                const double win = 0.42 + 0.5 * std::cos(kPi * x)
                                        + 0.08 * std::cos(2.0 * kPi * x);
                weight = 2.0 * cutoffNorm * sinc * win;
            }
            m_table[base + size_t(k + m_radius)] = float(weight);
            weightSum += weight;
        }
        // Every phase must sum to one, or the level would ripple as the phase
        // of the output drifts.
        if (std::fabs(weightSum) > 1e-8) {
            const double inv = 1.0 / weightSum;
            for (int i = 0; i < m_taps; ++i)
                m_table[base + size_t(i)] = float(double(m_table[base + size_t(i)]) * inv);
        }
    }
}

void HopResampler::reset()
{
    std::fill(m_ring.begin(), m_ring.end(), 0.0f);
    m_pos = 0.0;
    m_baseIndex = -m_radius;
    m_written = m_radius;
}

int HopResampler::process(const float *in, int n, float *out, int outCap)
{
    if (n <= 0 || outCap <= 0) return 0;
    if (m_bypass) {
        const int count = std::min(n, outCap);
        std::memcpy(out, in, size_t(count) * sizeof(float));
        return count;
    }

    float *ring = m_ring.data();
    const size_t mask = m_mask;
    long long written = m_written;
    for (int i = 0; i < n; ++i) {
        const float v = in[i];
        ring[size_t(written++) & mask] = std::isfinite(v) ? v : 0.0f;
    }
    m_written = written;

    const long long lastIndex = m_baseIndex + written - 1;
    const int radius = m_radius;
    const int taps = m_taps;
    const int phases = m_phases;
    const float *table = m_table.data();
    const double step = m_step;
    double pos = m_pos;
    int count = 0;

    while (pos + double(radius) <= double(lastIndex)) {
        const long long center = (long long)std::floor(pos);
        const double frac = pos - double(center);
        int phaseIdx = int(std::floor(frac * double(phases) + 0.5));
        long long centerAdj = center;
        if (phaseIdx >= phases) { phaseIdx = 0; centerAdj += 1; }

        if (count >= outCap) {
            // Not reachable when the caller allocates by maxOut(); advance the
            // position anyway so that the timing of what follows stays right.
            pos += step;
            continue;
        }

        const size_t coeffBase = size_t(phaseIdx) * size_t(taps);
        const long long ringStart = centerAdj - radius - m_baseIndex;
        float acc = 0.0f;
        for (int t = 0; t < taps; ++t)
            acc += ring[size_t(ringStart + t) & mask] * table[coeffBase + size_t(t)];
        out[count++] = acc;
        pos += step;
    }

    m_pos = pos;
    return count;
}

} // namespace rr
