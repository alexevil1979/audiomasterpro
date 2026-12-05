// Biquad design (RBJ Audio EQ Cookbook) and response evaluation.
#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include "Params.h"

namespace amp {

constexpr double kPi = 3.14159265358979323846;

inline double dbToLin(double db) { return std::pow(10.0, db / 20.0); }
inline double linToDb(double v) { return 20.0 * std::log10(std::max(v, 1e-12)); }
inline double finiteClamp(double v, double lo, double hi, double fallback) {
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

struct Coeffs { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };

inline Coeffs normalise(double b0, double b1, double b2, double a0, double a1, double a2) {
    return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

inline Coeffs design(FilterType type, double fs, double freq, double gainDb, double q) {
    freq = std::clamp(freq, 10.0, fs * 0.49);
    q = std::clamp(q, 0.1, 40.0);
    const double w = 2 * kPi * freq / fs, c = std::cos(w), s = std::sin(w), alpha = s / (2 * q);
    const double A = std::pow(10.0, gainDb / 40.0), k = 2 * std::sqrt(A) * alpha;
    switch (type) {
    case FilterType::Peak:
        return normalise(1 + alpha * A, -2 * c, 1 - alpha * A, 1 + alpha / A, -2 * c, 1 - alpha / A);
    case FilterType::LowShelf:
        return normalise(A * ((A + 1) - (A - 1) * c + k), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - k),
                         (A + 1) + (A - 1) * c + k, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - k);
    case FilterType::HighShelf:
        return normalise(A * ((A + 1) + (A - 1) * c + k), -2 * A * ((A - 1) + (A + 1) * c), A * ((A + 1) + (A - 1) * c - k),
                         (A + 1) - (A - 1) * c + k, 2 * ((A - 1) - (A + 1) * c), (A + 1) - (A - 1) * c - k);
    case FilterType::LowPass:
        return normalise((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + alpha, -2 * c, 1 - alpha);
    case FilterType::HighPass:
        return normalise((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + alpha, -2 * c, 1 - alpha);
    case FilterType::Notch:
        return normalise(1, -2 * c, 1, 1 + alpha, -2 * c, 1 - alpha);
    case FilterType::BandPass:
        return normalise(alpha, 0, -alpha, 1 + alpha, -2 * c, 1 - alpha);
    case FilterType::AllPass:
        return normalise(1 - alpha, -2 * c, 1 + alpha, 1 + alpha, -2 * c, 1 - alpha);
    default:
        return {};
    }
}

// A band is one biquad, except Tilt: complementary shelves (-g/2 below the pivot, +g/2 above).
struct BandCoeffs { Coeffs s[2]; int count = 1; };

inline BandCoeffs designBand(FilterType type, double fs, double freq, double gainDb, double q) {
    BandCoeffs r;
    if (type == FilterType::Tilt) {
        r.s[0] = design(FilterType::LowShelf, fs, freq, -gainDb / 2, 0.5);
        r.s[1] = design(FilterType::HighShelf, fs, freq, gainDb / 2, 0.5);
        r.count = 2;
    } else {
        r.s[0] = design(type, fs, freq, gainDb, q);
    }
    return r;
}

inline std::complex<double> response(const Coeffs& c, double fs, double f) {
    const std::complex<double> z1 = std::polar(1.0, -2 * kPi * f / fs), z2 = z1 * z1;
    return (c.b0 + c.b1 * z1 + c.b2 * z2) / (1.0 + c.a1 * z1 + c.a2 * z2);
}

struct BiquadState {
    double z1 = 0, z2 = 0;
    double process(const Coeffs& c, double x) { // transposed direct form II
        const double y = c.b0 * x + z1;
        z1 = c.b1 * x - c.a1 * y + z2;
        z2 = c.b2 * x - c.a2 * y;
        return y;
    }
};

// Clamp everything arriving from another process.
inline Params sanitise(const Params& in) {
    Params p = in;
    const Params d = defaultParams();
    auto fix = [](double& v, double lo, double hi, double def) { v = finiteClamp(v, lo, hi, def); };
    fix(p.preampDb, -24, 24, 0); fix(p.masterDb, -96, 12, 0);
    for (auto& b : p.bands) {
        b.enabled = b.enabled != 0;
        b.type = std::clamp(b.type, 0, static_cast<int32_t>(FilterType::Count) - 1);
        fix(b.freq, 10, 40000, 1000); fix(b.gainDb, -24, 24, 0); fix(b.q, 0.1, 40, 1);
    }
    fix(p.compThresholdDb, -80, 0, d.compThresholdDb); fix(p.compRatio, 1, 40, d.compRatio);
    fix(p.compAttackMs, 0.1, 500, d.compAttackMs); fix(p.compReleaseMs, 5, 3000, d.compReleaseMs);
    fix(p.compKneeDb, 0, 24, d.compKneeDb); fix(p.compMakeupDb, -12, 24, 0);
    fix(p.gateThresholdDb, -100, 0, d.gateThresholdDb); fix(p.gateRatio, 1, 40, d.gateRatio);
    fix(p.gateAttackMs, 0.1, 500, d.gateAttackMs); fix(p.gateReleaseMs, 5, 3000, d.gateReleaseMs);
    fix(p.gateHoldMs, 0, 2000, d.gateHoldMs);
    fix(p.width, 0, 2, 1); fix(p.balance, -1, 1, 0); fix(p.midDb, -24, 12, 0); fix(p.sideDb, -24, 12, 0);
    fix(p.limiterCeilingDb, -24, 0, d.limiterCeilingDb); fix(p.limiterDriveDb, 0, 24, 0);
    fix(p.limiterReleaseMs, 5, 1000, d.limiterReleaseMs);
    p.convOn = p.convOn != 0;
    fix(p.convGainDb, -36, 24, 0);
    return p;
}

} // namespace amp
