// AudioMaster Pro endpoint effect APO. Loaded by the Windows audio engine (audiodg.exe).
#include <windows.h>
#include <unknwn.h>
#include <audioenginebaseapo.h>
#include <audiomediatype.h>
#include <mmreg.h>
#include <propsys.h>
#include <new>
#include <string>
#include "Guids.h"
#include "../dsp/Processor.h"
#include "../ipc/ImpulseFile.h"
#include "../ipc/Shared.h"

namespace {

HMODULE g_module;
volatile LONG g_objects;

// The audio engine aggregates APOs, so a non-delegating IUnknown is required.
struct INonDelegating {
    virtual HRESULT STDMETHODCALLTYPE InnerQueryInterface(REFIID, void**) = 0;
    virtual ULONG STDMETHODCALLTYPE InnerAddRef() = 0;
    virtual ULONG STDMETHODCALLTYPE InnerRelease() = 0;
};

bool isFloat32(IAudioMediaType* type, UNCOMPRESSEDAUDIOFORMAT& f) {
    return type && SUCCEEDED(type->GetUncompressedAudioFormat(&f)) && f.guidFormatType == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT &&
           f.dwBytesPerSampleContainer == 4 && f.dwValidBitsPerSample == 32 && f.dwSamplesPerFrame >= 1 &&
           f.dwSamplesPerFrame <= 32 && f.fFramesPerSecond >= 8000 && f.fFramesPerSecond <= 384000;
}

// PKEY_AudioEndpoint_GUID from the endpoint property store the engine passes to Initialize.
std::wstring endpointKey(UINT32 size, const BYTE* data) {
    if (!data || size < sizeof(APOInitSystemEffects)) return {};
    const auto* init = reinterpret_cast<const APOInitSystemEffects*>(data);
    if (!init->pAPOEndpointProperties) return {};
    const PROPERTYKEY key = {{0x1da5d803, 0xd492, 0x4edd, {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}}, 4};
    PROPVARIANT value;
    PropVariantInit(&value);
    std::wstring result;
    if (SUCCEEDED(init->pAPOEndpointProperties->GetValue(key, &value)) && value.vt == VT_LPWSTR) result = amp::deviceKey(value.pwszVal);
    PropVariantClear(&value);
    return result;
}

class Apo final : public IAudioProcessingObject, public IAudioProcessingObjectRT,
                  public IAudioProcessingObjectConfiguration, public IAudioSystemEffects, public INonDelegating {
public:
    explicit Apo(IUnknown* outer)
        : outer_(outer ? outer : reinterpret_cast<IUnknown*>(static_cast<INonDelegating*>(this))) {
        InterlockedIncrement(&g_objects);
    }
    ~Apo() {
        stopLoader();
        InterlockedDecrement(&g_objects);
    }

    STDMETHODIMP QueryInterface(REFIID id, void** out) override { return outer_->QueryInterface(id, out); }
    STDMETHODIMP_(ULONG) AddRef() override { return outer_->AddRef(); }
    STDMETHODIMP_(ULONG) Release() override { return outer_->Release(); }

    STDMETHODIMP InnerQueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        if (id == __uuidof(IUnknown)) *out = static_cast<INonDelegating*>(this);
        else if (id == __uuidof(IAudioProcessingObject)) *out = static_cast<IAudioProcessingObject*>(this);
        else if (id == __uuidof(IAudioProcessingObjectRT)) *out = static_cast<IAudioProcessingObjectRT*>(this);
        else if (id == __uuidof(IAudioProcessingObjectConfiguration)) *out = static_cast<IAudioProcessingObjectConfiguration*>(this);
        else if (id == __uuidof(IAudioSystemEffects)) *out = static_cast<IAudioSystemEffects*>(this);
        else { *out = nullptr; return E_NOINTERFACE; }
        static_cast<IUnknown*>(*out)->AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) InnerAddRef() override { return InterlockedIncrement(&refs_); }
    STDMETHODIMP_(ULONG) InnerRelease() override {
        const ULONG n = InterlockedDecrement(&refs_);
        if (!n) delete this;
        return n;
    }

    // IAudioProcessingObject
    STDMETHODIMP Reset() override { return S_OK; }
    STDMETHODIMP GetLatency(HNSTIME* latency) override {
        if (!latency) return E_POINTER;
        *latency = locked_ ? static_cast<HNSTIME>(processor_.latencyFrames() * 1e7 / sampleRate_) : 22500;
        return S_OK;
    }
    STDMETHODIMP GetRegistrationProperties(APO_REG_PROPERTIES** out) override {
        if (!out) return E_POINTER;
        auto* p = static_cast<APO_REG_PROPERTIES*>(CoTaskMemAlloc(sizeof(APO_REG_PROPERTIES)));
        if (!p) return E_OUTOFMEMORY;
        *p = {};
        p->clsid = CLSID_AudioMasterApo;
        p->Flags = APO_FLAG_DEFAULT;
        wcscpy_s(p->szFriendlyName, L"AudioMaster Pro");
        wcscpy_s(p->szCopyrightInfo, L"AudioMaster Pro");
        p->u32MajorVersion = 1;
        p->u32MinInputConnections = p->u32MaxInputConnections = 1;
        p->u32MinOutputConnections = p->u32MaxOutputConnections = 1;
        p->u32MaxInstances = 0xffffffff;
        p->u32NumAPOInterfaces = 1;
        p->iidAPOInterfaceList[0] = __uuidof(IAudioProcessingObject);
        *out = p;
        return S_OK;
    }
    STDMETHODIMP Initialize(UINT32 size, BYTE* data) override {
        device_ = endpointKey(size, data);
        channel_.create(device_); // without it the APO still runs with default (transparent) parameters
        return S_OK;
    }
    STDMETHODIMP IsInputFormatSupported(IAudioMediaType* opposite, IAudioMediaType* requested, IAudioMediaType** supported) override {
        return negotiate(opposite, requested, supported);
    }
    STDMETHODIMP IsOutputFormatSupported(IAudioMediaType* opposite, IAudioMediaType* requested, IAudioMediaType** supported) override {
        return negotiate(opposite, requested, supported);
    }
    STDMETHODIMP GetInputChannelCount(UINT32* count) override {
        if (!count) return E_POINTER;
        *count = channels_;
        return S_OK;
    }

    // IAudioProcessingObjectConfiguration
    STDMETHODIMP LockForProcess(UINT32 numIn, APO_CONNECTION_DESCRIPTOR** in, UINT32 numOut, APO_CONNECTION_DESCRIPTOR** out) override {
        if (numIn != 1 || numOut != 1 || !in || !out) return E_INVALIDARG;
        UNCOMPRESSEDAUDIOFORMAT fi{}, fo{};
        if (!isFloat32(in[0]->pFormat, fi) || !isFloat32(out[0]->pFormat, fo) || fi.dwSamplesPerFrame != fo.dwSamplesPerFrame ||
            fi.fFramesPerSecond != fo.fFramesPerSecond)
            return APOERR_FORMAT_NOT_SUPPORTED;
        channels_ = fi.dwSamplesPerFrame;
        sampleRate_ = fi.fFramesPerSecond;
        stopLoader();
        try {
            processor_.prepare(sampleRate_, channels_);
        } catch (...) {
            return E_OUTOFMEMORY;
        }
        amp::Params p = amp::defaultParams();
        if (channel_.get()) {
            lastSeq_ = -1;
            amp::readParams(*channel_.get(), lastSeq_, p);
        } else {
            amp::loadState(p, device_);
        }
        processor_.setParams(p);
        wantedIr_ = amp::sanitise(p).irId;
        startLoader();
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        ticksPerSecond_ = static_cast<double>(f.QuadPart);
        locked_ = true;
        return S_OK;
    }
    STDMETHODIMP UnlockForProcess() override {
        locked_ = false;
        stopLoader();
        return S_OK;
    }

    // IAudioProcessingObjectRT: no allocation, locks or system I/O below.
    STDMETHODIMP_(void) APOProcess(UINT32, APO_CONNECTION_PROPERTY** in, UINT32, APO_CONNECTION_PROPERTY** out) override {
        const UINT32 frames = in[0]->u32ValidFrameCount;
        auto* input = reinterpret_cast<float*>(in[0]->pBuffer);
        auto* output = reinterpret_cast<float*>(out[0]->pBuffer);
        const bool silent = in[0]->u32BufferFlags == BUFFER_SILENT;
        if (silent) memset(input, 0, sizeof(float) * frames * channels_);

        amp::SharedBlock* block = channel_.get();
        amp::Params p;
        if (block && amp::readParams(*block, lastSeq_, p)) {
            processor_.setParams(p);
            wantedIr_.store(p.irId, std::memory_order_relaxed);
        }

        if (block && block->loudnessReset != lastReset_) {
            lastReset_ = block->loudnessReset;
            processor_.resetLoudness();
        }

        LARGE_INTEGER start, end;
        QueryPerformanceCounter(&start);
        // Channels beyond kMaxChannels cannot be processed: pass the stream through untouched.
        if (channels_ <= amp::kMaxChannels) processor_.process(input, output, static_cast<int>(frames));
        else if (output != input) memcpy(output, input, sizeof(float) * frames * channels_);
        QueryPerformanceCounter(&end);

        if (block && frames) {
            amp::Meters m = processor_.meters();
            m.load = static_cast<float>((end.QuadPart - start.QuadPart) / ticksPerSecond_ / (frames / sampleRate_));
            block->meters = m;
            LONG w = block->spectrumWrite;
            for (UINT32 n = 0; n < frames; ++n) {
                const float* s = output + static_cast<size_t>(n) * channels_;
                block->spectrum[static_cast<uint32_t>(w) % amp::kSpectrumSize] = channels_ > 1 ? 0.5f * (s[0] + s[1]) : s[0];
                ++w;
            }
            block->spectrumWrite = w;
            LONG v = block->scopeWrite;
            for (UINT32 n = 0; n < frames; ++n, ++v) {
                const float* s = output + static_cast<size_t>(n) * channels_;
                const size_t at = 2 * (static_cast<uint32_t>(v) % amp::kScopeSize);
                block->scope[at] = s[0];
                block->scope[at + 1] = channels_ > 1 ? s[1] : s[0];
            }
            block->scopeWrite = v;
        }
        out[0]->u32ValidFrameCount = frames;
        // The delay line may still hold audio after the input turns silent.
        out[0]->u32BufferFlags = BUFFER_VALID;
    }
    STDMETHODIMP_(UINT32) CalcInputFrames(UINT32 frames) override { return frames; }
    STDMETHODIMP_(UINT32) CalcOutputFrames(UINT32 frames) override { return frames; }

private:
    // Impulse responses are read, resampled and transformed on this thread, never on the audio thread.
    // If it cannot start, audio simply runs without convolution.
    void startLoader() {
        loadedIr_ = 0;
        failures_ = 0;
        stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (stop_) loader_ = CreateThread(nullptr, 0, &Apo::loaderEntry, this, 0, nullptr);
    }
    void stopLoader() {
        if (loader_) {
            SetEvent(stop_);
            WaitForSingleObject(loader_, INFINITE);
            CloseHandle(loader_);
            loader_ = nullptr;
        }
        if (stop_) CloseHandle(stop_);
        stop_ = nullptr;
    }
    static DWORD WINAPI loaderEntry(void* self) {
        static_cast<Apo*>(self)->loadLoop();
        return 0;
    }
    void loadLoop() {
        DWORD wait = 0;
        unsigned long long failed = 0;
        while (WaitForSingleObject(stop_, wait) == WAIT_TIMEOUT) {
            wait = 100;
            amp::ConvolutionStage& stage = processor_.convolution();
            stage.collect();
            const unsigned long long id = wantedIr_.load(std::memory_order_relaxed);
            if (id == loadedIr_) continue;
            if (id == failed && failures_ > 0) { --failures_; continue; } // back off on a bad file
            if (amp::Convolver* next = amp::buildConvolver(id, sampleRate_)) {
                stage.publish(next);
                loadedIr_ = id;
            } else {
                failed = id;
                failures_ = 50;
            }
        }
    }

    static HRESULT negotiate(IAudioMediaType* opposite, IAudioMediaType* requested, IAudioMediaType** supported) {
        if (!requested || !supported) return E_POINTER;
        *supported = nullptr;
        UNCOMPRESSEDAUDIOFORMAT f{}, o{};
        if (!isFloat32(requested, f)) return APOERR_FORMAT_NOT_SUPPORTED;
        if (opposite && (!isFloat32(opposite, o) || o.dwSamplesPerFrame != f.dwSamplesPerFrame || o.fFramesPerSecond != f.fFramesPerSecond))
            return APOERR_FORMAT_NOT_SUPPORTED;
        requested->AddRef();
        *supported = requested;
        return S_OK;
    }

    IUnknown* outer_;
    volatile LONG refs_ = 1;
    amp::Processor processor_;
    amp::SharedChannel channel_;
    std::wstring device_;
    LONG lastSeq_ = -1, lastReset_ = 0;
    UINT32 channels_ = 2;
    double sampleRate_ = 48000, ticksPerSecond_ = 1;
    bool locked_ = false;
    std::atomic<unsigned long long> wantedIr_{0};
    unsigned long long loadedIr_ = 0; // loader thread only
    int failures_ = 0;
    HANDLE loader_ = nullptr, stop_ = nullptr;
};

class Factory final : public IClassFactory {
public:
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (id != __uuidof(IUnknown) && id != __uuidof(IClassFactory)) { *out = nullptr; return E_NOINTERFACE; }
        *out = static_cast<IClassFactory*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (outer && id != __uuidof(IUnknown)) return CLASS_E_NOAGGREGATION;
        Apo* apo = new (std::nothrow) Apo(outer);
        if (!apo) return E_OUTOFMEMORY;
        const HRESULT hr = apo->InnerQueryInterface(id, out);
        apo->InnerRelease();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL lock) override {
        lock ? InterlockedIncrement(&g_objects) : InterlockedDecrement(&g_objects);
        return S_OK;
    }
} g_factory;

LONG setString(const std::wstring& key, const wchar_t* name, const wchar_t* value) {
    return RegSetKeyValueW(HKEY_LOCAL_MACHINE, key.c_str(), name, REG_SZ, value, static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t)));
}
LONG setDword(const std::wstring& key, const wchar_t* name, DWORD value) {
    return RegSetKeyValueW(HKEY_LOCAL_MACHINE, key.c_str(), name, REG_DWORD, &value, sizeof value);
}

std::wstring clsidString() {
    wchar_t s[64];
    StringFromGUID2(CLSID_AudioMasterApo, s, 64);
    return s;
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID id, void** out) {
    if (clsid != CLSID_AudioMasterApo) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface(id, out);
}

STDAPI DllCanUnloadNow() { return g_objects ? S_FALSE : S_OK; }

// regsvr32 (elevated): COM class plus the audio engine's APO catalogue entry.
STDAPI DllRegisterServer() {
    wchar_t path[MAX_PATH];
    if (!GetModuleFileNameW(g_module, path, MAX_PATH)) return E_FAIL;
    const std::wstring id = clsidString();
    const std::wstring com = L"SOFTWARE\\Classes\\CLSID\\" + id;
    const std::wstring apo = L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\" + id;
    LONG e = 0;
    e |= setString(com, nullptr, L"AudioMaster Pro APO");
    e |= setString(com + L"\\InprocServer32", nullptr, path);
    e |= setString(com + L"\\InprocServer32", L"ThreadingModel", L"Both");
    e |= setString(apo, L"FriendlyName", L"AudioMaster Pro");
    e |= setString(apo, L"Copyright", L"AudioMaster Pro");
    e |= setDword(apo, L"MajorVersion", 1);
    e |= setDword(apo, L"MinorVersion", 0);
    e |= setDword(apo, L"Flags", APO_FLAG_DEFAULT);
    e |= setDword(apo, L"MinInputConnections", 1);
    e |= setDword(apo, L"MaxInputConnections", 1);
    e |= setDword(apo, L"MinOutputConnections", 1);
    e |= setDword(apo, L"MaxOutputConnections", 1);
    e |= setDword(apo, L"MaxInstances", 0xffffffff);
    e |= setDword(apo, L"NumAPOInterfaces", 1);
    e |= setString(apo, L"APOInterface0", L"{FD7F2B29-24D0-4B5C-B177-592C39F9CA10}");
    return e ? E_ACCESSDENIED : S_OK;
}

STDAPI DllUnregisterServer() {
    const std::wstring id = clsidString();
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, (L"SOFTWARE\\Classes\\CLSID\\" + id).c_str());
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, (L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\" + id).c_str());
    return S_OK;
}
