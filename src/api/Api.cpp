// C ABI used by the UI, so the displayed curves come from the same code that filters the audio.
#include "../dsp/Processor.h"
#include "../ipc/ImpulseFile.h"
#include "../ipc/Shared.h"
#include <cstring>
#include <map>

#define API extern "C" __declspec(dllexport)

namespace {
std::map<std::wstring, amp::SharedChannel> g_channels; // one per device; "" is the common profile
amp::SharedBlock* block(const wchar_t* device) {
    const std::wstring key = amp::deviceKey(device);
    amp::SharedChannel& c = g_channels[key];
    return c.open(key) ? c.get() : nullptr;
}
}
API int ampParamsSize() { return static_cast<int>(sizeof(amp::Params)); }
API int ampMetersSize() { return static_cast<int>(sizeof(amp::Meters)); }
API void ampDefaults(amp::Params* p) { *p = amp::defaultParams(); }

API void ampResponse(const amp::Params* p, double fs, const double* freqs, int count, int band, double* outDb) {
    for (int i = 0; i < count; ++i) outDb[i] = amp::eqResponseDb(*p, fs, freqs[i], band);
}

// Pushes the parameters to a running APO without storing them. Returns 1 if it was reached.
API int ampPush(const amp::Params* p, const wchar_t* device) {
    amp::SharedBlock* b = block(device);
    if (b) amp::writeParams(*b, *p);
    return b ? 1 : 0;
}

// Persists a profile and pushes it. Returns bit 0: saved, bit 1: live.
API int ampApply(const amp::Params* p, const wchar_t* device) {
    const int saved = amp::saveState(*p, amp::deviceKey(device)) ? 1 : 0;
    return saved | (ampPush(p, device) << 1);
}

// Removes a device's own profile so that it follows the common one again.
API void ampForget(const wchar_t* device) {
    const std::wstring key = amp::deviceKey(device);
    if (!key.empty()) DeleteFileW(amp::statePath(key).c_str());
}

// Returns 0 when no APO has created the shared block.
API int ampMeters(const wchar_t* device, amp::Meters* out) {
    const amp::SharedBlock* b = block(device);
    if (!b) return 0;
    *out = b->meters;
    return 1;
}

API int ampSpectrum(const wchar_t* device, float* out, int count) {
    const amp::SharedBlock* b = block(device);
    if (!b || count <= 0 || count > static_cast<int>(amp::kSpectrumSize)) return 0;
    const uint32_t start = static_cast<uint32_t>(b->spectrumWrite) - static_cast<uint32_t>(count);
    for (int i = 0; i < count; ++i) out[i] = b->spectrum[(start + i) % amp::kSpectrumSize];
    return 1;
}

// Latest `frames` stereo pairs (interleaved L, R) of the processed signal.
API int ampScope(const wchar_t* device, float* out, int frames) {
    const amp::SharedBlock* b = block(device);
    if (!b || frames <= 0 || frames > static_cast<int>(amp::kScopeSize)) return 0;
    const uint32_t start = static_cast<uint32_t>(b->scopeWrite) - static_cast<uint32_t>(frames);
    for (int i = 0; i < frames; ++i) {
        const size_t at = 2 * ((start + i) % amp::kScopeSize);
        out[2 * i] = b->scope[at];
        out[2 * i + 1] = b->scope[at + 1];
    }
    return 1;
}

API void ampResetLoudness(const wchar_t* device) {
    if (amp::SharedBlock* b = block(device)) InterlockedIncrement(&b->loudnessReset);
}

struct IrInfo {
    unsigned long long id;
    uint32_t frames, channels, sampleRate, reserved;
    double peakDb;
};

// Validates a WAV impulse response and stores it for the APO. Returns an amp::IrError code.
API int ampImportIr(const wchar_t* path, IrInfo* info) {
    try {
        std::vector<uint8_t> data;
        if (!path || !info || !amp::readWholeFile(path, data, amp::kMaxWavBytes)) return amp::kIrRead;
        amp::Impulse ir;
        if (const amp::IrError e = amp::parseWav(data, ir)) return e;
        *info = {};
        info->frames = static_cast<uint32_t>(ir.channel[0].size());
        info->channels = ir.channel[1].empty() ? 1 : 2;
        info->sampleRate = static_cast<uint32_t>(ir.sampleRate);
        info->peakDb = amp::peakResponseDb(ir);
        return amp::saveImpulse(ir, info->id) ? amp::kIrOk : amp::kIrWrite;
    } catch (...) {
        return amp::kIrRead;
    }
}
