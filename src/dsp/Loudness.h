// Loudness per ITU-R BS.1770-4 / EBU R128 for the front stereo pair: momentary (400 ms),
// short-term (3 s) and gated integrated. No allocation: integrated blocks live in a histogram.
#pragma once
#include <cstring>
#include "Filters.h"

namespace amp {

class LoudnessMeter {
public:
    static constexpr float kSilence = -120.f;

    void prepare(double fs, int channels) {
        channels_ = std::clamp(channels, 1, 2);
        hop_ = std::max(1, static_cast<int>(std::lround(fs * 0.1)));
        // K-weighting designed for the actual sample rate: high shelf, then high-pass.
        double K = std::tan(kPi * 1681.974450955533 / fs), Q = 0.7071752369554196;
        const double Vh = std::pow(10.0, 3.999843853973347 / 20), Vb = std::pow(Vh, 0.4996667741545416);
        shelf_ = normalise(Vh + Vb * K / Q + K * K, 2 * (K * K - Vh), Vh - Vb * K / Q + K * K, 1 + K / Q + K * K, 2 * (K * K - 1), 1 - K / Q + K * K);
        K = std::tan(kPi * 38.13547087602444 / fs);
        Q = 0.5003270373238773;
        const double a0 = 1 + K / Q + K * K;
        highPass_ = {1, -2, 1, 2 * (K * K - 1) / a0, (1 - K / Q + K * K) / a0};
        std::memset(state_, 0, sizeof state_);
        reset();
    }

    void reset() {
        std::memset(ring_, 0, sizeof ring_);
        std::memset(count_, 0, sizeof count_);
        std::memset(energy_, 0, sizeof energy_);
        sum_ = 0;
        filled_ = position_ = samples_ = 0;
        momentary_ = shortTerm_ = integrated_ = kSilence;
    }

    void processFrame(const double* frame) {
        for (int ch = 0; ch < channels_; ++ch) {
            const double y = state_[ch][1].process(highPass_, state_[ch][0].process(shelf_, frame[ch]));
            sum_ += y * y;
        }
        if (++samples_ < hop_) return;
        ring_[position_] = sum_ / hop_;
        position_ = (position_ + 1) % kShortHops;
        filled_ = std::min(filled_ + 1, kShortHops);
        sum_ = 0;
        samples_ = 0;
        if (filled_ >= 4) {
            const double block = average(4);
            momentary_ = toLufs(block);
            if (momentary_ > kAbsoluteGate) { // 400 ms gating blocks, 75 % overlap
                const int bin = std::min(kBins - 1, static_cast<int>((momentary_ - kAbsoluteGate) * 10));
                ++count_[bin];
                energy_[bin] += block;
                integrate();
            }
        }
        if (filled_ == kShortHops) shortTerm_ = toLufs(average(kShortHops));
    }

    float momentary() const { return momentary_; }
    float shortTerm() const { return shortTerm_; }
    float integrated() const { return integrated_; }

private:
    static constexpr int kShortHops = 30, kBins = 900; // -70 .. +20 LUFS in 0.1 LU steps
    static constexpr float kAbsoluteGate = -70.f;

    static float toLufs(double e) { return e > 1e-12 ? static_cast<float>(-0.691 + 10 * std::log10(e)) : kSilence; }

    double average(int hops) const {
        double s = 0;
        for (int i = 1; i <= hops; ++i) s += ring_[(position_ + kShortHops - i) % kShortHops];
        return s / hops;
    }

    void integrate() {
        double e = 0;
        unsigned long long n = 0;
        for (int i = 0; i < kBins; ++i) { e += energy_[i]; n += count_[i]; }
        const float gate = toLufs(e / n) - 10; // relative gate
        e = 0;
        n = 0;
        for (int i = std::max(0, static_cast<int>(std::ceil((gate - kAbsoluteGate) * 10))); i < kBins; ++i) { e += energy_[i]; n += count_[i]; }
        integrated_ = n ? toLufs(e / n) : kSilence;
    }

    Coeffs shelf_, highPass_;
    BiquadState state_[2][2];
    double ring_[kShortHops]{}, energy_[kBins]{}, sum_ = 0;
    unsigned count_[kBins]{};
    int channels_ = 2, hop_ = 4800, samples_ = 0, position_ = 0, filled_ = 0;
    float momentary_ = kSilence, shortTerm_ = kSilence, integrated_ = kSilence;
};

} // namespace amp
