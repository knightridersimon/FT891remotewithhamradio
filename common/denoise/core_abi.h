// The C entry points of HamNoise's denoise core, as this server calls them.
//
// The core is HamNoise's published denoise.wasm — 4.8 MB, and it is the whole
// network: 4.5 MB of it is the two INT8 models with their weights, 64 kB the
// vectorised convolution kernel, plus one self-contained 21 MB linear memory.
// It imports nothing at all (no WASI, no emscripten runtime), and the thirteen
// denoise_web_* functions it exports are the same wrappers web/wasm/denoise_web.c
// provides: model select, the hop buffers, the look-ahead. The mathematics
// exists nowhere else, so the module is compiled into the server rather than
// replaced (see wasmcore.cpp) — without it there is no denoising at all,
// only the audio passing through.
//
// A copy of the module is embedded in the server as a Qt resource,
// :/denoise/wasm/denoise.wasm, from common/denoise/denoise.qrc.
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// The module, handed over once by the host: the server reads it out of its Qt
// resources, the test program out of a file on disk. The bytes are copied, so
// the caller may free its buffer. 0 on success.
int  mptf_core_set_module(const void *data, size_t size);

// 0 on success.
int  cw_mptf_init(void);
void cw_mptf_reset(void);
// One hop of 96 samples at 9.6 kHz. `enabled` 0 makes the core keep its state
// without producing anything; the caller mixes its own dry signal then.
// Returns the number of output samples, or -1 on error.
int  cw_mptf_process_hop(int enabled, float *in, float *out, float *gains);
const float *cw_mptf_in_spec_ptr(void);
const float *cw_mptf_out_spec_ptr(void);
// Look-ahead of the model, in hops: the dry signal must be delayed by as much
// for the crossfade between the two to stay in phase.
int  cw_mptf_latency_hops(void);

int  voice_mptf_init(void);
void voice_mptf_reset(void);
int  voice_mptf_process_hop(int enabled, float *in, float *out, float *gains);
const float *voice_mptf_in_spec_ptr(void);
const float *voice_mptf_out_spec_ptr(void);
int  voice_mptf_latency_hops(void);

// 1 when the module loaded and answered, 0 when it did not: the server then
// sends the receive audio untouched, and the client shows the core as missing.
int  mptf_core_present(void);

// Why it is not there, for the server's log: the resource missing, the module
// rejected, a trap. Static, never null.
const char *mptf_core_error(void);

#ifdef __cplusplus
}
#endif
