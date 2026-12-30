// HamNoise's denoise core, out of its module and into the server.
//
// denoise.wasm is the whole network: two INT8 models with their weights, the
// vectorised kernel, and one self-contained 21 MB memory. It imports nothing
// — no WASI, no emscripten runtime — and exports the thirteen denoise_web_*
// wrappers of web/wasm/denoise_web.c. This file loads it once, keeps it
// resident, and answers the core_abi.h calls out of it.
//
// wasm-micro-runtime runs it: a fast interpreter, statically linked, with the
// SIMD proposal the kernel is compiled for. No JIT, no extra file to install
// and no WebView: the server is one executable as before. The module itself
// comes from the Qt resources, :/denoise/wasm/denoise.wasm, so there is no
// path to get wrong on Windows or in a Debian package either.
//
// The arithmetic stays in there. Denoiser streams audio through this file and
// nothing else: if the module cannot be loaded, mptf_core_present() says 0
// and the receive audio is passed through untouched.
//
// No Qt here on purpose: the same file is built into the standalone test
// program of test/denoise, which runs on a machine that has no Qt at all.
#include "core_abi.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "wasm_export.h"

namespace {

// The geometry the module reports, and the one Denoiser is built around: a
// mismatch means this is not the module HamNoise publishes, and reading its
// hop buffers anyway would be reading out of bounds.
constexpr uint32_t kSampleRate = 9600;
constexpr uint32_t kHop        = 96;
constexpr uint32_t kBins       = 193;

struct Core {
    int    model = -1;          // which network the module currently holds
    bool   tried = false;       // the resources were looked at once
    bool   ready = false;
    uint32_t inPtr = 0;
    uint32_t outPtr = 0;
    uint32_t gainsPtr = 0;
    uint32_t inSpecPtr = 0;
    uint32_t outSpecPtr = 0;
    std::string error;          // why it is not there, when it is not

    std::vector<unsigned char> wasm;   // must outlive the module
    wasm_module_t module = nullptr;
    wasm_module_inst_t inst = nullptr;
    wasm_exec_env_t env = nullptr;
    wasm_function_inst_t init = nullptr;
    wasm_function_inst_t reset = nullptr;
    wasm_function_inst_t setModel = nullptr;
    wasm_function_inst_t processHop = nullptr;
    wasm_function_inst_t latency = nullptr;
};

Core &core()
{
    // Never destroyed: the module is loaded into it, and the module must not
    // outlive its bytes.
    static Core *c = new Core;
    return *c;
}

// Calls a wasm function with i32 arguments and an i32 result. false when the
// module trapped: the exception is cleared, so that the audio path keeps
// running rather than raising it on every hop.
bool callI32(wasm_function_inst_t fn, const uint32_t *args, uint32_t argc,
             uint32_t *result)
{
    Core &c = core();
    uint32_t argv[2] = {0, 0};
    for (uint32_t i = 0; i < argc && i < 2; ++i) argv[i] = args[i];

    if (!wasm_runtime_call_wasm(c.env, fn, argc, argv)) return false;
    if (wasm_runtime_get_exception(c.inst)) {
        wasm_runtime_clear_exception(c.inst);
        return false;
    }
    if (result) *result = argv[0];
    return true;
}

uint32_t call0(wasm_function_inst_t fn, bool *ok)
{
    uint32_t r = 0;
    const bool res = callI32(fn, nullptr, 0, &r);
    if (ok) *ok = res;
    return res ? r : 0;
}

uint32_t call1(wasm_function_inst_t fn, uint32_t a, bool *ok)
{
    uint32_t r = 0;
    const bool res = callI32(fn, &a, 1, &r);
    if (ok) *ok = res;
    return res ? r : 0;
}

// A host pointer onto the module's own memory. The memory is allocated at
// instantiation and the module never grows it, so the address stays good.
void *wasmPtr(uint32_t appOffset)
{
    Core &c = core();
    if (!c.inst || appOffset == 0) return nullptr;
    return wasm_runtime_addr_app_to_native(c.inst, appOffset);
}

// Records why the core is not there, for the server's log as well as stderr:
// a Windows build has no console, and "the denoise does nothing" is a poor
// thing to have to guess at.
void fail(const std::string &why)
{
    core().error = why;
    std::fprintf(stderr, "denoise: %s\n", why.c_str());
}

bool ensureLoaded()
{
    Core &c = core();
    if (c.tried) return c.ready;
    c.tried = true;

    if (c.wasm.size() < 1024) {
        if (c.error.empty())
            c.error = "no module was handed over (denoise.wasm missing?)";
        return false;
    }

    char err[256] = {0};
    wasm_runtime_init();

    c.module = wasm_runtime_load(c.wasm.data(), uint32_t(c.wasm.size()),
                                 err, sizeof(err));
    if (!c.module) {
        fail(std::string("module rejected: ") + err);
        return false;
    }

    // The module asks for 342 pages of 64 kB and never grows, and its stack
    // lives inside that memory: the host heap is not used, nothing is imported.
    c.inst = wasm_runtime_instantiate(c.module, 64 * 1024, 0, err, sizeof(err));
    if (!c.inst) {
        fail(std::string("instantiation failed: ") + err);
        return false;
    }
    c.env = wasm_runtime_create_exec_env(c.inst, 64 * 1024);
    if (!c.env) {
        fail("no execution environment");
        return false;
    }

    // emscripten's entry point, the one its glue calls before anything else.
    if (wasm_function_inst_t initialize =
            wasm_runtime_lookup_function(c.inst, "_initialize"))
        call0(initialize, nullptr);

    c.init       = wasm_runtime_lookup_function(c.inst, "denoise_web_init");
    c.reset      = wasm_runtime_lookup_function(c.inst, "denoise_web_reset");
    c.setModel   = wasm_runtime_lookup_function(c.inst, "denoise_web_set_model");
    c.processHop = wasm_runtime_lookup_function(c.inst, "denoise_web_process_hop");
    wasm_function_inst_t sampleRate =
        wasm_runtime_lookup_function(c.inst, "denoise_web_sample_rate");
    wasm_function_inst_t hopLength =
        wasm_runtime_lookup_function(c.inst, "denoise_web_hop_length");
    wasm_function_inst_t inputBins =
        wasm_runtime_lookup_function(c.inst, "denoise_web_input_bins");
    c.latency    = wasm_runtime_lookup_function(c.inst, "denoise_web_algorithmic_latency_hops");
    wasm_function_inst_t inPtrF =
        wasm_runtime_lookup_function(c.inst, "denoise_web_input_ptr");
    wasm_function_inst_t outPtrF =
        wasm_runtime_lookup_function(c.inst, "denoise_web_output_ptr");
    wasm_function_inst_t gainsPtrF =
        wasm_runtime_lookup_function(c.inst, "denoise_web_gains_ptr");
    wasm_function_inst_t inSpecF =
        wasm_runtime_lookup_function(c.inst, "denoise_web_in_spec_ptr");
    wasm_function_inst_t outSpecF =
        wasm_runtime_lookup_function(c.inst, "denoise_web_out_spec_ptr");

    if (!c.init || !c.reset || !c.setModel || !c.processHop || !sampleRate
        || !hopLength || !inputBins || !c.latency || !inPtrF || !outPtrF
        || !gainsPtrF) {
        fail("the module does not export the denoise_web entry points");
        return false;
    }

    bool ok = false;
    const uint32_t status = call0(c.init, &ok);
    if (!ok || status != 0) {
        fail("the core refused to start (status " + std::to_string(status) + ")");
        return false;
    }

    if (call0(sampleRate, nullptr) != kSampleRate
        || call0(hopLength, nullptr) != kHop
        || call0(inputBins, nullptr) != kBins) {
        fail("unexpected core geometry: "
             + std::to_string(call0(sampleRate, nullptr)) + " Hz, hop "
             + std::to_string(call0(hopLength, nullptr)) + ", "
             + std::to_string(call0(inputBins, nullptr)) + " bins");
        return false;
    }

    c.inPtr      = call0(inPtrF, nullptr);
    c.outPtr     = call0(outPtrF, nullptr);
    c.gainsPtr   = call0(gainsPtrF, nullptr);
    c.inSpecPtr  = inSpecF  ? call0(inSpecF, nullptr)  : 0;
    c.outSpecPtr = outSpecF ? call0(outSpecF, nullptr) : 0;
    c.model = -1;

    c.ready = !!(wasmPtr(c.inPtr) && wasmPtr(c.outPtr));
    if (!c.ready) fail("the core's hop buffers are not addressable");
    return c.ready;
}

// The module holds one network at a time; denoise_web_set_model resets both
// when it changes, which is what a model change means anyway.
bool selectModel(int model)
{
    Core &c = core();
    if (!c.ready) return false;
    if (c.model == model) return true;

    bool ok = false;
    const uint32_t status = call1(c.setModel, uint32_t(model), &ok);
    if (!ok || status != 0) {
        fail("model " + std::to_string(model) + " refused (status "
             + std::to_string(status) + ")");
        return false;
    }
    c.model = model;
    return true;
}

int runHop(int model, int enabled, float *in, float *out, float *gains)
{
    Core &c = core();
    if (!selectModel(model)) return -1;

    if (float *dst = static_cast<float *>(wasmPtr(c.inPtr)))
        std::memcpy(dst, in, sizeof(float) * kHop);
    else
        return -1;

    bool ok = false;
    const uint32_t produced = call1(c.processHop, uint32_t(enabled), &ok);
    if (!ok) return -1;

    if (float *src = static_cast<float *>(wasmPtr(c.outPtr)))
        std::memcpy(out, src, sizeof(float) * kHop);
    if (gains) {
        if (const float *g = static_cast<const float *>(wasmPtr(c.gainsPtr)))
            std::memcpy(gains, g, sizeof(float) * kBins);
    }
    return int(produced);
}

int latencyOf(int model)
{
    // Per model, and only valid for the model the module holds: ask it every
    // time rather than caching one network's look-ahead for the other.
    if (!selectModel(model)) return 0;
    return int(call0(core().latency, nullptr));
}

void resetModels()
{
    Core &c = core();
    if (!c.ready || !c.reset) return;
    call0(c.reset, nullptr);   // denoise_web_reset clears both networks
    c.model = -1;
}

const float *specOf(bool input)
{
    const uint32_t ptr = input ? core().inSpecPtr : core().outSpecPtr;
    return static_cast<const float *>(wasmPtr(ptr));
}

} // namespace

extern "C" {

int mptf_core_set_module(const void *data, size_t size)
{
    Core &c = core();
    if (c.tried) return c.ready ? 0 : -1;   // one attempt only
    if (!data || size < 1024) {
        c.error = "the module handed over is empty";
        c.tried = true;
        return -1;
    }
    const unsigned char *p = static_cast<const unsigned char *>(data);
    c.wasm.assign(p, p + size);
    return 0;
}

int mptf_core_present(void) { return ensureLoaded() ? 1 : 0; }

const char *mptf_core_error(void)
{
    const std::string &why = core().error;
    return why.empty() ? "the core was not asked for" : why.c_str();
}

int  cw_mptf_init(void) { return ensureLoaded() ? 0 : -1; }
void cw_mptf_reset(void) { resetModels(); }
int  cw_mptf_process_hop(int enabled, float *in, float *out, float *gains)
{
    return runHop(0, enabled, in, out, gains);
}
const float *cw_mptf_in_spec_ptr(void) { return specOf(true); }
const float *cw_mptf_out_spec_ptr(void) { return specOf(false); }
int  cw_mptf_latency_hops(void) { return latencyOf(0); }

int  voice_mptf_init(void) { return ensureLoaded() ? 0 : -1; }
void voice_mptf_reset(void) { resetModels(); }
int  voice_mptf_process_hop(int enabled, float *in, float *out, float *gains)
{
    return runHop(1, enabled, in, out, gains);
}
const float *voice_mptf_in_spec_ptr(void) { return specOf(true); }
const float *voice_mptf_out_spec_ptr(void) { return specOf(false); }
int  voice_mptf_latency_hops(void) { return latencyOf(1); }

} // extern "C"
