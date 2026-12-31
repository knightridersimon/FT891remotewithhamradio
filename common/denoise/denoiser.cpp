#include "denoiser.h"

#include "core_abi.h"

#include <algorithm>
#include <cmath>

namespace rr {

// From HamNoise's worklet: 0.08 s to cross from one model to the other, and
// 0.03 s to ramp the output in once the buffer is primed.
static constexpr double kModelFadeSeconds  = 0.08;
static constexpr double kOutputRampSeconds = 0.03;

// One block of the audio path: 20 ms at 48 kHz. The server hands over 10 ms
// frames, but nothing here may depend on the caller's frame count.
static constexpr size_t kBlock = 960;

// How fast the strength takes effect: a twentieth of the range per hop, so the
// whole of it in 200 ms. A slider moves in steps of that size by itself; the
// DEFAULT key does not, and a jump there would be a click.
static constexpr float kDepthStep = 0.05f;

Denoiser::Denoiser()
    : m_in(kBlock, 0.0f)
    , m_hopIn(kHop, 0.0f)
    , m_hopOut(kHop, 0.0f)
    , m_hopMix(kHop, 0.0f)
    , m_gains(kBins, 0.0f)
{
    // Nothing is loaded here: the module brings 21 MB of memory with it, and
    // it belongs to the thread that will feed it. configure() does it, once,
    // when the audio stream opens.
}

bool Denoiser::loadCore(const void *data, size_t size)
{
    const bool ok = mptf_core_set_module(data, size) == 0;
    if (!ok) m_state.available = false;
    return ok;
}

bool Denoiser::configure(int sampleRate)
{
    m_rate = sampleRate > 0 ? sampleRate : 48000;

    m_available = mptf_core_present() != 0;
    if (m_available) {
        // HamNoise initialises both models and only then trusts the core: a
        // half-initialised one answers nothing sensible.
        if (cw_mptf_init() != 0 || voice_mptf_init() != 0) m_available = false;
    }
    m_state.available = m_available;

    m_down.init(m_rate, kCoreRate, 16, int(kBlock));
    m_up.init(kCoreRate, m_rate, 8, kHop);
    m_downOut.assign(size_t(m_down.maxOut(int(kBlock))), 0.0f);
    m_upOut.assign(size_t(m_up.maxOut(kHop)), 0.0f);

    // One second of output: the buffer below asks for a few hundred samples,
    // and the ring drops its oldest samples rather than growing.
    m_outRing.assign(size_t(m_rate), 0.0f);

    reset();
    return m_available;
}

void Denoiser::setState(const DenoiseState &s)
{
    const DenoiseState old = m_state;

    m_state.enabled  = s.enabled;
    m_state.gain     = std::min(2.0, std::max(0.0, s.gain));
    m_state.strength = std::min(1.0, std::max(0.0, s.strength));
    m_state.bufferMs = std::min(kDenoiseMaxBufferMs,
                                std::max(kDenoiseMinBufferMs, s.bufferMs));

    const int model = s.model == kDenoiseModelCw ? kDenoiseModelCw : kDenoiseModelVoice;
    if (model != old.model) {
        setModel(model);        // resets the streaming state and fades in
        return;
    }
    if (m_state.enabled != old.enabled) {
        reset();                // no stale hop, no stale buffer, faded in
        return;
    }
    if (m_state.bufferMs != old.bufferMs) updatePrime();
}

void Denoiser::setModel(int model)
{
    m_state.model = model == kDenoiseModelCw ? kDenoiseModelCw : kDenoiseModelVoice;
    if (m_available) {   // a model change makes the core's state meaningless
        cw_mptf_reset();
        voice_mptf_reset();
    }
    resetStreaming();
    startFade();
}

void Denoiser::reset()
{
    if (m_available) {
        cw_mptf_reset();
        voice_mptf_reset();
    }
    resetStreaming();
    m_ramp = size_t(std::max(1.0, kOutputRampSeconds * double(m_rate)));
    updatePrime();
    startFade();
}

void Denoiser::resetStreaming()
{
    m_down.reset();
    m_up.reset();
    m_outRead = m_outWrite = m_outFill = 0;
    m_hopFill = 0;
    std::fill(m_hopIn.begin(), m_hopIn.end(), 0.0f);
    std::fill(m_hopMix.begin(), m_hopMix.end(), 0.0f);
    resetDryDelay();
    m_depth = float(m_state.strength);
    m_primed = false;
    m_rampLeft = 0;
    m_lastOut = 0.0f;
}

void Denoiser::updatePrime()
{
    // At least 10 ms, or the ramp of the output would have nothing to work
    // with; otherwise what the operator asked for.
    m_prime = std::max<size_t>(size_t(m_rate / 100),
                               size_t(m_state.bufferMs) * size_t(m_rate) / 1000);
    if (m_outFill < m_prime) {
        m_primed = false;
        m_rampLeft = 0;
    }
}

void Denoiser::startFade()
{
    m_fade = std::max(1, int(kModelFadeSeconds * double(kCoreRate)));
    m_fadeLeft = m_fade;
}

float Denoiser::nextFade()
{
    if (m_fadeLeft <= 0) return 1.0f;
    const float g = 1.0f - float(m_fadeLeft) / float(m_fade);
    --m_fadeLeft;
    return std::min(1.0f, std::max(0.0f, g));
}

void Denoiser::resetDryDelay()
{
    m_drySamples = m_available ? size_t(std::max(0, coreLatencyHops())) * size_t(kHop) : 0;
    m_dryRing.assign(std::max<size_t>(1, m_drySamples), 0.0f);
    m_dryPos = 0;
    // The look-ahead travels with the settings: it is part of what the receive
    // path costs, and only the side that holds the core can measure it.
    m_state.lookAheadMs = int(m_drySamples * 1000 / size_t(kCoreRate));
}

float Denoiser::nextDelayedDry(float x)
{
    if (m_drySamples == 0 || m_dryRing.empty()) return x;
    const float delayed = m_dryRing[m_dryPos];
    m_dryRing[m_dryPos] = x;
    m_dryPos = (m_dryPos + 1) % m_dryRing.size();
    return delayed;
}

int Denoiser::coreProcess(int enabled)
{
    if (!m_available) return -1;
    if (m_state.model == kDenoiseModelCw)
        return cw_mptf_process_hop(enabled, m_hopIn.data(), m_hopOut.data(), m_gains.data());
    return voice_mptf_process_hop(enabled, m_hopIn.data(), m_hopOut.data(), m_gains.data());
}

int Denoiser::coreLatencyHops() const
{
    if (!m_available) return 0;
    return m_state.model == kDenoiseModelCw ? cw_mptf_latency_hops()
                                            : voice_mptf_latency_hops();
}

void Denoiser::pushCoreSample(float x)
{
    m_hopIn[size_t(m_hopFill)] = x;
    if (++m_hopFill < kHop) return;

    const int produced = coreProcess(m_state.enabled ? 1 : 0);
    if (produced >= 0) {
        const float target = float(m_state.strength);
        if (m_depth < target)      m_depth = std::min(target, m_depth + kDepthStep);
        else if (m_depth > target) m_depth = std::max(target, m_depth - kDepthStep);
        for (int i = 0; i < kHop; ++i) {
            const float dry = nextDelayedDry(m_hopIn[size_t(i)]);
            const float wet = produced > 0 ? m_hopOut[size_t(i)] : 0.0f;
            const float fade = nextFade();
            // STRENGTH is how far the crossfade goes: at the default, 1, this
            // is exactly the mix it always was; lower leaves part of the dry
            // signal — its bass included — in place of the denoised one.
            const float depth = fade * m_depth;
            m_hopMix[size_t(i)] = m_state.enabled ? dry + (wet - dry) * depth : dry;
        }
        const int n = m_up.process(m_hopMix.data(), kHop, m_upOut.data(), int(m_upOut.size()));
        for (int i = 0; i < n; ++i) pushOutput(m_upOut[size_t(i)]);
    }
    m_hopFill = 0;
}

void Denoiser::pushOutput(float v)
{
    const size_t cap = m_outRing.size();
    if (m_outFill >= cap) {          // keep the queue bounded, drop the oldest
        m_outRead = (m_outRead + 1) % cap;
        --m_outFill;
    }
    m_outRing[m_outWrite] = v;
    m_outWrite = (m_outWrite + 1) % cap;
    ++m_outFill;
}

float Denoiser::nextOutput()
{
    const size_t cap = m_outRing.size();
    if (cap == 0) return 0.0f;

    if (!m_primed) {
        if (m_outFill < m_prime) return 0.0f;
        m_primed = true;
        m_rampLeft = m_ramp;
    }
    if (m_outFill == 0) {           // starved: fall back to silence, not a repeat
        m_primed = false;
        m_rampLeft = 0;
        m_lastOut *= 0.98f;
        return m_lastOut;
    }

    float v = m_outRing[m_outRead];
    m_outRead = (m_outRead + 1) % cap;
    --m_outFill;
    if (m_rampLeft > 0) {
        v *= 1.0f - float(m_rampLeft) / float(m_ramp);
        --m_rampLeft;
    }
    m_lastOut = v;
    return v;
}

void Denoiser::process(int16_t *pcm, size_t frames)
{
    if (!m_available || !m_state.enabled || !pcm || frames == 0) return;

    size_t done = 0;
    while (done < frames) {
        const size_t n = std::min(kBlock, frames - done);
        int16_t *p = pcm + done;

        for (size_t i = 0; i < n; ++i) m_in[i] = float(p[i]) / 32768.0f;
        const int down = m_down.process(m_in.data(), int(n), m_downOut.data(),
                                        int(m_downOut.size()));
        for (int i = 0; i < down; ++i) pushCoreSample(m_downOut[size_t(i)]);

        const float gain = float(m_state.gain);
        for (size_t i = 0; i < n; ++i) {
            float v = nextOutput() * gain;
            if (v > 1.0f) v = 1.0f;
            if (v < -1.0f) v = -1.0f;
            p[i] = int16_t(v * 32767.0f);
        }
        done += n;
    }
}

} // namespace rr
