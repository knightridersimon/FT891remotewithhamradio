// What the server links when the wasm runtime is left out of the build
// (configure -DFT891_DENOISE=OFF).
//
// It is not a denoiser and never pretends to be one: mptf_core_present()
// returns 0, so Denoiser reports itself unavailable, passes the audio through
// and adds no latency. The client shows the core as missing.
#include "core_abi.h"

namespace {
// Where the core would leave its spectrum: 193 bins, as web/wasm does. Only
// reachable if a caller asks for it without checking mptf_core_present().
float g_spec[193];
}

extern "C" {

int  cw_mptf_init(void) { return 0; }
void cw_mptf_reset(void) {}
int  cw_mptf_process_hop(int, float *, float *, float *) { return 0; }
const float *cw_mptf_in_spec_ptr(void) { return g_spec; }
const float *cw_mptf_out_spec_ptr(void) { return g_spec; }
int  cw_mptf_latency_hops(void) { return 0; }

int  voice_mptf_init(void) { return 0; }
void voice_mptf_reset(void) {}
int  voice_mptf_process_hop(int, float *, float *, float *) { return 0; }
const float *voice_mptf_in_spec_ptr(void) { return g_spec; }
const float *voice_mptf_out_spec_ptr(void) { return g_spec; }
int  voice_mptf_latency_hops(void) { return 0; }

int  mptf_core_set_module(const void *, size_t) { return -1; }
int  mptf_core_present(void) { return 0; }
const char *mptf_core_error(void) { return "built without the denoise runtime"; }

} // extern "C"
