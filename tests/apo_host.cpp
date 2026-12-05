// Drives the APO DLL the way the audio engine does (aggregation, negotiation, lock, process),
// and controls it through the UI DLL. Needs no installation or elevation.
#include <windows.h>
#include <audioenginebaseapo.h>
#include <audiomediatype.h>
#include <mmreg.h>
#include <propsys.h>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include "../src/apo/Guids.h"
#include "../src/dsp/Processor.h"

static int failures = 0;
#define CHECK(cond, text) do { const bool ok_ = (cond); std::printf("%s %s\n", ok_ ? "ok  " : "FAIL", text); if (!ok_) ++failures; } while (0)

struct FloatType final : IAudioMediaType {
    UNCOMPRESSEDAUDIOFORMAT f{KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, 2, 4, 32, 48000.f, 3};
    STDMETHODIMP QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP IsCompressedFormat(BOOL* c) override { *c = FALSE; return S_OK; }
    STDMETHODIMP IsEqual(IAudioMediaType*, DWORD*) override { return E_NOTIMPL; }
    STDMETHODIMP_(const WAVEFORMATEX*) GetAudioFormat() override { return nullptr; }
    STDMETHODIMP GetUncompressedAudioFormat(UNCOMPRESSEDAUDIOFORMAT* out) override { *out = f; return S_OK; }
};

struct Endpoint final : IPropertyStore {
    const wchar_t* guid;
    explicit Endpoint(const wchar_t* g) : guid(g) {}
    STDMETHODIMP QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP GetCount(DWORD*) override { return E_NOTIMPL; }
    STDMETHODIMP GetAt(DWORD, PROPERTYKEY*) override { return E_NOTIMPL; }
    STDMETHODIMP GetValue(REFPROPERTYKEY, PROPVARIANT* v) override {
        v->vt = VT_LPWSTR;
        v->pwszVal = static_cast<wchar_t*>(CoTaskMemAlloc((wcslen(guid) + 1) * sizeof(wchar_t)));
        wcscpy_s(v->pwszVal, wcslen(guid) + 1, guid);
        return S_OK;
    }
    STDMETHODIMP SetValue(REFPROPERTYKEY, REFPROPVARIANT) override { return E_NOTIMPL; }
    STDMETHODIMP Commit() override { return E_NOTIMPL; }
};

struct Outer final : IUnknown {
    STDMETHODIMP QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
};

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) return 2;
    HMODULE apoDll = LoadLibraryW(argv[1]), apiDll = LoadLibraryW(argv[2]);
    CHECK(apoDll && apiDll, "DLLs load");
    if (!apoDll || !apiDll) return 1;
    auto getClass = reinterpret_cast<HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**)>(GetProcAddress(apoDll, "DllGetClassObject"));
    auto apply = reinterpret_cast<int (*)(const amp::Params*, const wchar_t*)>(GetProcAddress(apiDll, "ampApply"));
    auto meters = reinterpret_cast<int (*)(const wchar_t*, amp::Meters*)>(GetProcAddress(apiDll, "ampMeters"));

    IClassFactory* factory = nullptr;
    CHECK(SUCCEEDED(getClass(CLSID_AudioMasterApo, __uuidof(IClassFactory), reinterpret_cast<void**>(&factory))), "class factory");
    Outer outer;
    IUnknown* inner = nullptr;
    CHECK(SUCCEEDED(factory->CreateInstance(&outer, __uuidof(IUnknown), reinterpret_cast<void**>(&inner))), "aggregated creation");
    IAudioProcessingObject* apo = nullptr;
    IAudioProcessingObjectRT* rt = nullptr;
    IAudioProcessingObjectConfiguration* config = nullptr;
    inner->QueryInterface(__uuidof(IAudioProcessingObject), reinterpret_cast<void**>(&apo));
    inner->QueryInterface(__uuidof(IAudioProcessingObjectRT), reinterpret_cast<void**>(&rt));
    inner->QueryInterface(__uuidof(IAudioProcessingObjectConfiguration), reinterpret_cast<void**>(&config));
    CHECK(apo && rt && config, "APO interfaces");
    if (!apo || !rt || !config) return 1;

    APO_REG_PROPERTIES* reg = nullptr;
    CHECK(SUCCEEDED(apo->GetRegistrationProperties(&reg)) && reg->clsid == CLSID_AudioMasterApo, "registration properties");
    CoTaskMemFree(reg);
    CHECK(SUCCEEDED(apo->Initialize(0, nullptr)), "initialize");
    FloatType type;
    IAudioMediaType* supported = nullptr;
    CHECK(apo->IsInputFormatSupported(&type, &type, &supported) == S_OK, "float32 accepted");
    FloatType pcm;
    pcm.f.guidFormatType = KSDATAFORMAT_SUBTYPE_PCM;
    CHECK(FAILED(apo->IsInputFormatSupported(nullptr, &pcm, &supported)), "PCM rejected");

    constexpr int kFrames = 480;
    std::vector<float> buffer(kFrames * 2);
    APO_CONNECTION_DESCRIPTOR desc{APO_CONNECTION_BUFFER_TYPE_EXTERNAL, reinterpret_cast<UINT_PTR>(buffer.data()), kFrames, &type, APO_CONNECTION_DESCRIPTOR_SIGNATURE};
    APO_CONNECTION_DESCRIPTOR* descriptors[1] = {&desc};
    CHECK(SUCCEEDED(config->LockForProcess(1, descriptors, 1, descriptors)), "lock for process");
    HNSTIME latency = 0;
    apo->GetLatency(&latency);
    CHECK(latency > 15000 && latency < 30000, "latency about 2 ms");

    int sample = 0;
    auto levelDb = [&] {
        double energy = 0;
        for (int block = 0; block < 100; ++block) {
            for (int i = 0; i < kFrames; ++i, ++sample)
                buffer[2 * i] = buffer[2 * i + 1] = static_cast<float>(0.1 * std::sin(2 * amp::kPi * 1000 * sample / 48000.0));
            APO_CONNECTION_PROPERTY p{reinterpret_cast<UINT_PTR>(buffer.data()), kFrames, BUFFER_VALID, APO_CONNECTION_PROPERTY_SIGNATURE};
            APO_CONNECTION_PROPERTY* pp[1] = {&p};
            rt->APOProcess(1, pp, 1, pp);
            if (block >= 50)
                for (float x : buffer) energy += double(x) * x;
        }
        return 10 * std::log10(energy / (50 * buffer.size())) - 10 * std::log10(0.005);
    };

    amp::Params params = amp::defaultParams();
    CHECK(apply(&params, nullptr) == 3, "UI DLL saves state and reaches the APO");
    CHECK(std::abs(levelDb()) < 0.01, "flat settings leave level unchanged");
    params.bands[0] = {1, 0, 1000, -12, 1};
    apply(&params, nullptr);
    CHECK(std::abs(levelDb() + 12) < 0.05, "live -12 dB band changes the audio");
    params.bypass = 1;
    apply(&params, nullptr);
    CHECK(std::abs(levelDb()) < 0.01, "bypass restores level");
    amp::Meters m{};
    CHECK(meters(nullptr, &m) && m.blocks == 300 && m.sampleRate == 48000.f, "meters flow back to the UI");

    // Per-device profiles: each endpoint gets its own settings, others fall back to the common profile.
    auto startDevice = [&](const wchar_t* guid) {
        IAudioProcessingObject* a = nullptr;
        factory->CreateInstance(nullptr, __uuidof(IAudioProcessingObject), reinterpret_cast<void**>(&a));
        Endpoint store(guid);
        APOInitSystemEffects init{};
        init.APOInit.cbSize = sizeof init;
        init.APOInit.clsid = CLSID_AudioMasterApo;
        init.pAPOEndpointProperties = &store;
        a->Initialize(sizeof init, reinterpret_cast<BYTE*>(&init));
        return a;
    };
    auto levelOf = [&](IAudioProcessingObject* a) {
        IAudioProcessingObjectRT* r = nullptr;
        IAudioProcessingObjectConfiguration* c = nullptr;
        a->QueryInterface(__uuidof(IAudioProcessingObjectRT), reinterpret_cast<void**>(&r));
        a->QueryInterface(__uuidof(IAudioProcessingObjectConfiguration), reinterpret_cast<void**>(&c));
        c->LockForProcess(1, descriptors, 1, descriptors);
        IAudioProcessingObjectRT* previous = rt;
        rt = r;
        const double db = levelDb();
        rt = previous;
        c->UnlockForProcess();
        c->Release();
        r->Release();
        return db;
    };
    const wchar_t* own = L"{AAAAAAAA-0000-0000-0000-000000000001}";
    amp::Params common = amp::defaultParams(), special = amp::defaultParams();
    common.masterDb = -3;
    special.masterDb = -9;
    apply(&common, nullptr);
    apply(&special, own);
    IAudioProcessingObject* first = startDevice(own);
    IAudioProcessingObject* second = startDevice(L"{AAAAAAAA-0000-0000-0000-000000000002}");
    CHECK(std::abs(levelOf(first) + 9) < 0.05, "device with its own profile");
    CHECK(std::abs(levelOf(second) + 3) < 0.05, "other device follows the common profile");
    special.masterDb = -6;
    CHECK(apply(&special, own) == 3 && std::abs(levelOf(first) + 6) < 0.05, "live change reaches only that device");
    CHECK(std::abs(levelOf(second) + 3) < 0.05, "other device unchanged");
    first->Release();
    second->Release();

    auto scope = reinterpret_cast<int (*)(const wchar_t*, float*, int)>(GetProcAddress(apiDll, "ampScope"));
    auto resetLoudness = reinterpret_cast<void (*)(const wchar_t*)>(GetProcAddress(apiDll, "ampResetLoudness"));
    amp::Params flat = amp::defaultParams();
    apply(&flat, nullptr);
    levelDb(); // one second of tone on the first instance
    float pairs[512] = {};
    CHECK(scope(nullptr, pairs, 256) && pairs[101] == pairs[100] && meters(nullptr, &m) && m.lufsIntegrated > -40, "scope and loudness reach the UI");
    resetLoudness(nullptr);
    std::fill(buffer.begin(), buffer.end(), 0.f);
    APO_CONNECTION_PROPERTY quiet{reinterpret_cast<UINT_PTR>(buffer.data()), kFrames, BUFFER_SILENT, APO_CONNECTION_PROPERTY_SIGNATURE};
    APO_CONNECTION_PROPERTY* quietList[1] = {&quiet};
    rt->APOProcess(1, quietList, 1, quietList);
    CHECK(meters(nullptr, &m) && m.lufsIntegrated < -100, "loudness reset from the UI");

    // Impulse response: imported through the UI DLL, loaded by the APO's own thread while audio runs.
    {
        struct IrInfo { unsigned long long id; uint32_t frames, channels, sampleRate, reserved; double peakDb; } info{};
        auto importIr = reinterpret_cast<int (*)(const wchar_t*, IrInfo*)>(GetProcAddress(apiDll, "ampImportIr"));
        wchar_t dir[MAX_PATH];
        GetEnvironmentVariableW(L"AMP_STATE_DIR", dir, MAX_PATH);
        const std::wstring path = std::wstring(dir) + L"\\half.wav";
        const unsigned char half[] = {'R','I','F','F',38,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,1,0,0x80,0xBB,0,0,0,0x77,1,0,2,0,16,0,'d','a','t','a',2,0,0,0,0x00,0x40};
        FILE* file = nullptr;
        _wfopen_s(&file, path.c_str(), L"wb");
        if (file) { fwrite(half, 1, sizeof half, file); fclose(file); }
        CHECK(importIr(path.c_str(), &info) == 0 && info.id && std::abs(info.peakDb + 6.02) < 0.05, "WAV import");
        amp::Params q = amp::defaultParams();
        q.convOn = 1;
        q.irId = info.id;
        apply(&q, nullptr);
        auto settle = [&] { for (int i = 0; i < 6; ++i) { Sleep(60); levelDb(); } return levelDb(); };
        CHECK(std::abs(settle() + 6.02) < 0.05 && meters(nullptr, &m) && m.irTaps == 1, "response loaded while running");
        q.irId = 999; // no such file: the running response stays
        apply(&q, nullptr);
        CHECK(std::abs(settle() + 6.02) < 0.05, "missing file is ignored");
        q.irId = 0;
        apply(&q, nullptr);
        CHECK(std::abs(settle()) < 0.05, "response removed");
        q.irId = info.id;
        apply(&q, nullptr);
        for (int i = 0; i < 20; ++i) { // lock/unlock cycles while the loader is busy
            config->UnlockForProcess();
            config->LockForProcess(1, descriptors, 1, descriptors);
        }
        CHECK(std::abs(settle() + 6.02) < 0.05, "response survives restarting the stream");
    }

    // Optional arguments <seconds> <endpoint-guid>: after the checks, stream a test signal on that
    // endpoint so that the UI meters can be inspected.
    if (argc > 4) {
        IAudioProcessingObject* a = startDevice(argv[4]);
        IAudioProcessingObjectRT* r = nullptr;
        IAudioProcessingObjectConfiguration* c = nullptr;
        a->QueryInterface(__uuidof(IAudioProcessingObjectRT), reinterpret_cast<void**>(&r));
        a->QueryInterface(__uuidof(IAudioProcessingObjectConfiguration), reinterpret_cast<void**>(&c));
        c->LockForProcess(1, descriptors, 1, descriptors);
        const ULONGLONG until = GetTickCount64() + _wtoi(argv[3]) * 1000ULL;
        unsigned noise = 1;
        while (GetTickCount64() < until) {
            for (int i = 0; i < kFrames; ++i, ++sample) {
                noise = noise * 1103515245u + 12345u;
                const double n = (noise >> 16) / 65536.0 - 0.5;
                const double tone = 0.15 * std::sin(2 * amp::kPi * 440 * sample / 48000.0);
                buffer[2 * i] = static_cast<float>(tone + 0.12 * n);
                buffer[2 * i + 1] = static_cast<float>(tone - 0.04 * n);
            }
            APO_CONNECTION_PROPERTY p{reinterpret_cast<UINT_PTR>(buffer.data()), kFrames, BUFFER_VALID, APO_CONNECTION_PROPERTY_SIGNATURE};
            APO_CONNECTION_PROPERTY* pp[1] = {&p};
            r->APOProcess(1, pp, 1, pp);
            Sleep(10);
        }
        c->UnlockForProcess();
        c->Release();
        r->Release();
        a->Release();
    }

    config->UnlockForProcess();
    apo->Release(); rt->Release(); config->Release();
    inner->Release();
    std::printf("%d failed\n", failures);
    return failures ? 1 : 0;
}
