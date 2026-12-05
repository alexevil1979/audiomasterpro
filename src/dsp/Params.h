// Binary parameter/meter layout shared by the APO, the DSP DLL and the UI (mirrored in ui/Native.cs).
#pragma once
#include <cstdint>

namespace amp {

constexpr int kMaxBands = 32;
constexpr int kMaxChannels = 8;
constexpr uint32_t kParamsVersion = 1;
constexpr uint32_t kSpectrumSize = 65536;

enum class FilterType : int32_t {
    Peak, LowShelf, HighShelf, LowPass, HighPass, Notch, BandPass, AllPass, Tilt, Count
};

struct Band {
    int32_t enabled;
    int32_t type;
    double freq, gainDb, q;
};

struct Params {
    uint32_t version;
    int32_t bypass;
    double preampDb, masterDb;
    Band bands[kMaxBands];

    int32_t compOn, compAutoMakeup;
    double compThresholdDb, compRatio, compAttackMs, compReleaseMs, compKneeDb, compMakeupDb;

    int32_t gateOn, gateReserved;
    double gateThresholdDb, gateRatio, gateAttackMs, gateReleaseMs, gateHoldMs;

    int32_t swapChannels, mono;
    double width, balance, midDb, sideDb;

    int32_t limiterOn, limiterTruePeak;
    double limiterCeilingDb, limiterDriveDb, limiterReleaseMs;

    // Appended after the first release: older state files end here and keep these at their defaults.
    int32_t convOn, convReserved;
    double convGainDb;
    uint64_t irId;          // impulse response file in the state directory, 0 = none
};

struct Meters {
    float inPeak[2], outPeak[2], outRms[2], truePeak;
    float correlation, compReductionDb, gateReductionDb, limiterReductionDb;
    float sampleRate;
    uint32_t channels;
    uint32_t blocks;        // heartbeat: increments on every processed block
    float load;             // processing time / block duration
    uint32_t nonFinite;     // count of rejected NaN/Inf input samples
    float lufsMomentary, lufsShort, lufsIntegrated;
    uint32_t irTaps, irTruncated; // impulse response currently running
};

inline Params defaultParams() {
    Params p{};
    p.version = kParamsVersion;
    for (int i = 0; i < kMaxBands; ++i) p.bands[i] = {0, 0, 1000.0, 0.0, 1.0};
    p.compThresholdDb = -18; p.compRatio = 3; p.compAttackMs = 10; p.compReleaseMs = 120; p.compKneeDb = 6;
    p.gateThresholdDb = -60; p.gateRatio = 4; p.gateAttackMs = 2; p.gateReleaseMs = 150; p.gateHoldMs = 50;
    p.width = 1;
    // Safety limiter at 0 dBFS sample peak: it only acts on samples that would otherwise clip.
    p.limiterOn = 1; p.limiterTruePeak = 0; p.limiterCeilingDb = 0; p.limiterReleaseMs = 80;
    return p;
}

} // namespace amp
