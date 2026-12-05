// Real-time chain: preamp -> EQ -> convolution -> gate/expander -> compressor -> stereo -> master -> limiter.
// prepare() may allocate; setParams() and process() never do.
#pragma once
#include <vector>
#include "Convolver.h"
#include "Filters.h"
#include "Loudness.h"

namespace amp {

class Equalizer {
public:
    void prepare(double fs, int channels);
    void setParams(const Params& p);
    void processFrame(double* frame); // in place, `channels` samples

private:
    struct Slot {
        Band target{0, 0, 1000, 0, 1};
        int type = 0;
        double logF = 0, gain = 0, q = 1, mix = 0;
        BandCoeffs c;
        BiquadState z[kMaxChannels][2];
        bool active = false;
    };
    void update(Slot& s);
    Slot slots_[kMaxBands];
    double fs_ = 48000, smooth_ = 0, mixStep_ = 0;
    int channels_ = 2, tick_ = 0;
    bool primed_ = false;
};

// Gate/expander and soft-knee compressor with linked peak detection.
class Dynamics {
public:
    void prepare(double fs);
    void setParams(const Params& p);
    void processFrame(double* frame, int channels);
    double compReductionDb() const { return compGr_; }
    double gateReductionDb() const { return gateGr_; }

private:
    Params p_ = defaultParams();
    double fs_ = 48000, compGr_ = 0, gateGr_ = 0, makeup_ = 0;
    double compA_ = 0, compR_ = 0, gateA_ = 0, gateR_ = 0, makeupSmooth_ = 0, detRelease_ = 0, det_ = 0;
    int hold_ = 0, holdLength_ = 0;
};

// Look-ahead peak limiter with 4x oversampled true-peak detection. Constant latency, enabled or not.
class Limiter {
public:
    void prepare(double fs, int channels);
    void setParams(const Params& p);
    void processFrame(double* frame);
    int latency() const { return delay_; }
    double reductionDb() const { return -linToDb(applied_); }
    double detectPeak(int channel, double x, bool truePeak); // also used for metering

    static constexpr int kTaps = 24, kPhases = 4, kDetectorDelay = kTaps / 2;

private:
    double fir_[kPhases][kTaps]{};
    double history_[kMaxChannels][kTaps]{};
    int histPos_[kMaxChannels]{};
    std::vector<double> line_, minVal_, box_;
    std::vector<long long> minIdx_;
    int channels_ = 2, window_ = 96, delay_ = 0, linePos_ = 0, boxPos_ = 0, head_ = 0, tail_ = 0;
    long long n_ = 0;
    double boxSum_ = 0, held_ = 1, release_ = 0, applied_ = 1;
    double drive_ = 1, driveTarget_ = 1, ceiling_ = 1, ceilingTarget_ = 1, smooth_ = 0, fs_ = 48000;
    bool on_ = true, truePeak_ = true, primed_ = false;
};

class Processor {
public:
    void prepare(double sampleRate, int channels);
    void setParams(const Params& p);
    void process(const float* in, float* out, int frames); // interleaved; in == out allowed
    int latencyFrames() const { return limiter_.latency(); }
    const Meters& meters() const { return meters_; }
    void resetLoudness() { loudness_.reset(); }
    ConvolutionStage& convolution() { return conv_; } // the loader thread publishes kernels here

private:
    struct Gains { double pre = 1, master = 1, mid = 1, side = 1, width = 1, left = 1, right = 1, swap = 0, mono = 0, wet = 1; };
    Equalizer eq_;
    Dynamics dyn_;
    Limiter limiter_, tpMeter_;
    LoudnessMeter loudness_;
    ConvolutionStage conv_;
    Gains g_, t_;
    Params p_ = defaultParams();
    std::vector<double> dry_;
    int channels_ = 2, dryPos_ = 0;
    double fs_ = 48000, smooth_ = 0, meterDecay_ = 0;
    double peakIn_[2]{}, peakOut_[2]{}, ms_[2]{}, cross_ = 0, tp_ = 0;
    Meters meters_{};
    bool primed_ = false;
};

// Magnitude in dB of the whole EQ (band < 0, including preamp) or of one band.
double eqResponseDb(const Params& p, double fs, double freq, int band);

} // namespace amp
