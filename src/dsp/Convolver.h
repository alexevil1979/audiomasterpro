// Zero-latency FIR convolution for the front stereo pair: the first kBlock taps run in direct form,
// the rest as uniformly partitioned FFT convolution. Convolver objects are built off the real-time
// thread; ConvolutionStage hands them over without locks or allocation.
#pragma once
#include <atomic>
#include <complex>
#include <cstring>
#include <vector>
#include <xmmintrin.h>
#include "Filters.h"

namespace amp {

constexpr int kMaxIrTaps = 65536; // at the stream sample rate

struct Impulse {
    std::vector<float> channel[2]; // channel[1] empty for a mono response
    double sampleRate = 48000;
    bool truncated = false;
};

// Windowed-sinc resampling; amplitude is scaled so that the frequency response is preserved.
inline Impulse resample(const Impulse& in, double rate, int maxTaps = kMaxIrTaps) {
    Impulse out;
    out.sampleRate = rate;
    const double ratio = rate / in.sampleRate, cutoff = std::min(1.0, ratio);
    constexpr int kLobes = 32;
    for (int ch = 0; ch < 2; ++ch) {
        const auto& x = in.channel[ch];
        if (x.empty()) continue;
        const int size = static_cast<int>(x.size());
        const long long wanted = ratio == 1 ? size : static_cast<long long>(std::ceil(size * ratio));
        const int n = static_cast<int>(std::min<long long>(wanted, maxTaps));
        out.truncated = out.truncated || wanted > maxTaps;
        auto& y = out.channel[ch];
        y.resize(n);
        if (ratio == 1) {
            std::copy_n(x.begin(), n, y.begin());
        } else {
            const double span = kLobes / cutoff;
            for (int i = 0; i < n; ++i) {
                const double t = i / ratio;
                const int from = std::max(0, static_cast<int>(std::ceil(t - span))), to = std::min(size - 1, static_cast<int>(std::floor(t + span)));
                double sum = 0;
                for (int k = from; k <= to; ++k) {
                    const double d = t - k, a = kPi * d * cutoff;
                    const double sinc = d == 0 ? 1 : std::sin(a) / a;
                    const double w = 0.42 + 0.5 * std::cos(kPi * d / span) + 0.08 * std::cos(2 * kPi * d / span);
                    sum += x[k] * sinc * w;
                }
                y[i] = static_cast<float>(sum * cutoff / ratio);
            }
        }
        if (wanted > maxTaps) { // fade the cut end to avoid a step in the response
            const int fade = std::min(n, 512);
            for (int i = 0; i < fade; ++i) y[n - 1 - i] *= static_cast<float>(i) / fade;
        }
    }
    return out;
}

class Convolver {
public:
    // Spectra are stored as separate real/imaginary float arrays, padded to a multiple of four for SSE.
    // Their rounding noise stays far below 24-bit resolution; the direct head and the FFTs are double.
    static constexpr int kBlock = 128, kFft = 2 * kBlock, kBins = kBlock + 1, kStride = (kBins + 3) & ~3;
    using Complex = std::complex<double>;

    // `ir` must already be at the stream rate. An empty impulse yields an empty (inactive) convolver.
    Convolver(const Impulse& ir, unsigned long long id) : id_(id), truncated_(ir.truncated) {
        for (int i = 0; i < kBlock; ++i) twiddle_[i] = std::polar(1.0, -2 * kPi * i / kFft);
        taps_ = static_cast<int>(std::min<size_t>(ir.channel[0].size(), kMaxIrTaps));
        if (!taps_) return;
        partitions_ = (taps_ - 1) / kBlock; // beyond the direct head
        for (int ch = 0; ch < 2; ++ch) {
            const auto& h = ir.channel[ir.channel[ch].empty() ? 0 : ch];
            const int n = static_cast<int>(std::min<size_t>(h.size(), taps_));
            Channel& c = channels_[ch];
            for (int i = 0; i < std::min(n, kBlock); ++i) c.head[i] = h[i];
            c.kernel.assign(static_cast<size_t>(partitions_) * 2 * kStride, 0.f);
            c.spectra.assign(static_cast<size_t>(partitions_) * 2 * kStride, 0.f);
            for (int p = 0; p < partitions_; ++p) {
                Complex work[kFft]{};
                const int start = (p + 1) * kBlock;
                for (int i = 0; i < kBlock && start + i < n; ++i) work[i] = h[start + i];
                fft(work, false);
                store(work, &c.kernel[static_cast<size_t>(p) * 2 * kStride]);
            }
        }
    }

    int taps() const { return taps_; }
    bool truncated() const { return truncated_; }
    unsigned long long id() const { return id_; }

    void reset() {
        for (auto& c : channels_) {
            std::fill(c.spectra.begin(), c.spectra.end(), 0.f);
            std::memset(c.history, 0, sizeof c.history);
            std::memset(c.input, 0, sizeof c.input);
            std::memset(c.tail, 0, sizeof c.tail);
        }
        position_ = newest_ = 0;
    }

    // Replaces io[0..channels) with the convolved signal.
    void processFrame(double* io, int channels) {
        if (!taps_) return;
        channels = std::min(channels, 2);
        for (int ch = 0; ch < channels; ++ch) {
            Channel& c = channels_[ch];
            const double x = io[ch];
            // history is mirrored so the direct convolution reads a contiguous window
            const int at = kBlock - 1 - position_;
            c.history[at] = c.history[at + kBlock] = x;
            double y = c.tail[position_];
            for (int i = 0; i < kBlock; ++i) y += c.head[i] * c.history[at + i];
            c.input[kBlock + position_] = x;
            io[ch] = y;
        }
        if (++position_ < kBlock) return;
        position_ = 0;
        if (!partitions_) {
            for (int ch = 0; ch < channels; ++ch) std::memmove(channels_[ch].input, channels_[ch].input + kBlock, kBlock * sizeof(double));
            return;
        }
        newest_ = (newest_ + 1) % partitions_;
        for (int ch = 0; ch < channels; ++ch) {
            Channel& c = channels_[ch];
            Complex work[kFft];
            for (int i = 0; i < kFft; ++i) work[i] = c.input[i];
            fft(work, false);
            store(work, &c.spectra[static_cast<size_t>(newest_) * 2 * kStride]);
            alignas(16) float re[kStride]{}, im[kStride]{};
            for (int p = 0, slot = newest_; p < partitions_; ++p, slot = slot ? slot - 1 : partitions_ - 1) {
                const float* a = &c.spectra[static_cast<size_t>(slot) * 2 * kStride];
                const float* b = &c.kernel[static_cast<size_t>(p) * 2 * kStride];
                for (int k = 0; k < kStride; k += 4) {
                    const __m128 ar = _mm_loadu_ps(a + k), ai = _mm_loadu_ps(a + kStride + k);
                    const __m128 br = _mm_loadu_ps(b + k), bi = _mm_loadu_ps(b + kStride + k);
                    _mm_store_ps(re + k, _mm_add_ps(_mm_load_ps(re + k), _mm_sub_ps(_mm_mul_ps(ar, br), _mm_mul_ps(ai, bi))));
                    _mm_store_ps(im + k, _mm_add_ps(_mm_load_ps(im + k), _mm_add_ps(_mm_mul_ps(ar, bi), _mm_mul_ps(ai, br))));
                }
            }
            for (int k = 0; k < kBins; ++k) work[k] = Complex(re[k], im[k]);
            for (int k = kBins; k < kFft; ++k) work[k] = std::conj(work[kFft - k]);
            fft(work, true);
            for (int i = 0; i < kBlock; ++i) c.tail[i] = work[kBlock + i].real() / kFft; // overlap-save
            std::memmove(c.input, c.input + kBlock, kBlock * sizeof(double));
        }
    }

private:
    struct Channel {
        double head[kBlock]{}, history[2 * kBlock]{}, input[kFft]{}, tail[kBlock]{};
        std::vector<float> kernel, spectra; // per partition: kStride reals, then kStride imaginaries
    };

    static void store(const Complex* bins, float* to) {
        for (int k = 0; k < kBins; ++k) {
            to[k] = static_cast<float>(bins[k].real());
            to[kStride + k] = static_cast<float>(bins[k].imag());
        }
    }

    void fft(Complex* a, bool inverse) const {
        for (int i = 1, j = 0; i < kFft; ++i) {
            int bit = kFft >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) std::swap(a[i], a[j]);
        }
        for (int len = 2; len <= kFft; len <<= 1)
            for (int i = 0; i < kFft; i += len)
                for (int k = 0, step = kFft / len; k < len / 2; ++k) {
                    const Complex w = inverse ? std::conj(twiddle_[k * step]) : twiddle_[k * step];
                    const Complex v = a[i + k + len / 2];
                    const Complex t(v.real() * w.real() - v.imag() * w.imag(), v.real() * w.imag() + v.imag() * w.real());
                    a[i + k + len / 2] = a[i + k] - t;
                    a[i + k] += t;
                }
    }

    Complex twiddle_[kBlock];
    Channel channels_[2];
    unsigned long long id_;
    int taps_ = 0, partitions_ = 0, position_ = 0, newest_ = 0;
    bool truncated_;
};

// publish()/collect() belong to a single loader thread, processFrame() to the audio thread.
class ConvolutionStage {
public:
    ~ConvolutionStage() { clear(); }

    void prepare(double fs) { // not real-time; no other thread may be active
        clear();
        mix_ = 0;
        step_ = 1.0 / (0.05 * fs);
    }
    void publish(Convolver* next) {
        collect();
        delete incoming_.exchange(next);
    }
    void collect() { delete retired_.exchange(nullptr); }
    void adoptNow() { // not real-time: the first kernel is in place before audio starts
        if (Convolver* next = incoming_.exchange(nullptr)) {
            delete current_;
            current_ = next;
        }
    }
    void setParams(bool on, double gain) {
        on_ = on;
        gain_ = gain;
        if (!primed_) { smoothedGain_ = gain; primed_ = true; }
    }
    void reset() {
        if (current_) current_->reset();
        if (previous_) previous_->reset();
    }
    int taps() const { return current_ ? current_->taps() : 0; }
    bool truncated() const { return current_ && current_->truncated(); }

    void processFrame(double* frame, int channels) {
        if (!previous_ && !retired_.load(std::memory_order_acquire) && incoming_.load(std::memory_order_relaxed)) {
            Convolver* next = incoming_.exchange(nullptr);
            if (next) {
                if (current_ && mix_ > 0) { previous_ = current_; fade_ = 0; }
                else if (current_) retired_.store(current_, std::memory_order_release);
                current_ = next;
            }
        }
        const bool active = on_ && current_ && current_->taps();
        const double target = active ? 1.0 : 0.0;
        if (mix_ < target) mix_ = std::min(target, mix_ + step_);
        else if (mix_ > target) mix_ = std::max(target, mix_ - step_);
        smoothedGain_ += (gain_ - smoothedGain_) * step_ * 4;
        if (!current_) return;
        channels = std::min(channels, 2);
        double wet[2] = {frame[0], channels > 1 ? frame[1] : 0};
        current_->processFrame(wet, channels); // runs even when off so the history stays valid
        if (previous_) {
            double old[2] = {frame[0], channels > 1 ? frame[1] : 0};
            previous_->processFrame(old, channels);
            fade_ = std::min(1.0, fade_ + step_);
            // an empty kernel passes the input through, so removing a response fades to dry
            for (int ch = 0; ch < channels; ++ch) wet[ch] = old[ch] + fade_ * (wet[ch] - old[ch]);
            if (fade_ >= 1) {
                retired_.store(previous_, std::memory_order_release);
                previous_ = nullptr;
            }
        }
        if (mix_ == 0) return;
        for (int ch = 0; ch < channels; ++ch) frame[ch] += mix_ * (wet[ch] * smoothedGain_ - frame[ch]);
    }

private:
    void clear() {
        delete current_;
        delete previous_;
        delete incoming_.exchange(nullptr);
        delete retired_.exchange(nullptr);
        current_ = previous_ = nullptr;
    }
    std::atomic<Convolver*> incoming_{nullptr}, retired_{nullptr};
    Convolver *current_ = nullptr, *previous_ = nullptr;
    double mix_ = 0, fade_ = 0, step_ = 1.0 / 2400, gain_ = 1, smoothedGain_ = 1;
    bool on_ = false, primed_ = false;
};

} // namespace amp
