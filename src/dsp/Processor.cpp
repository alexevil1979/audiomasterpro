#include "Processor.h"
#include <xmmintrin.h>
#include <cstring>

namespace amp {
namespace {

constexpr int kControlInterval = 32;

double onePole(double ms, double fs) { return 1.0 - std::exp(-1.0 / (std::max(ms, 0.01) * 0.001 * fs)); }

bool approach(double& v, double target, double a) {
    if (v == target) return false;
    v += (target - v) * a;
    if (std::abs(target - v) < 1e-6) v = target;
    return true;
}

} // namespace

// ---------------------------------------------------------------- Equalizer

void Equalizer::prepare(double fs, int channels) {
    fs_ = fs;
    channels_ = std::clamp(channels, 1, kMaxChannels);
    smooth_ = onePole(15, fs / kControlInterval);
    mixStep_ = 1.0 / (0.010 * fs);
    for (auto& s : slots_) s = Slot{};
    tick_ = 0;
    primed_ = false;
}

void Equalizer::setParams(const Params& p) {
    for (int i = 0; i < kMaxBands; ++i) {
        Slot& s = slots_[i];
        s.target = p.bands[i];
        if (!primed_) {
            s.type = s.target.type;
            s.logF = std::log(s.target.freq);
            s.gain = s.target.gainDb;
            s.q = s.target.q;
            s.mix = s.target.enabled ? 1 : 0;
            s.active = s.target.enabled != 0;
            s.c = designBand(static_cast<FilterType>(s.type), fs_, s.target.freq, s.gain, s.q);
        }
    }
    primed_ = true;
}

void Equalizer::update(Slot& s) {
    const bool wanted = s.target.enabled != 0;
    if (!s.active && !wanted) return;
    bool redesign = false;
    if (!s.active || (s.mix == 0 && s.type != s.target.type)) {
        // Silent slot: safe to switch topology and snap to the target.
        s.type = s.target.type;
        s.logF = std::log(s.target.freq);
        s.gain = s.target.gainDb;
        s.q = s.target.q;
        std::memset(s.z, 0, sizeof s.z);
        s.active = true;
        redesign = true;
    } else if (s.type == s.target.type) {
        redesign |= approach(s.logF, std::log(s.target.freq), smooth_);
        redesign |= approach(s.gain, s.target.gainDb, smooth_);
        redesign |= approach(s.q, s.target.q, smooth_);
    }
    if (redesign) s.c = designBand(static_cast<FilterType>(s.type), fs_, std::exp(s.logF), s.gain, s.q);
    if (!wanted && s.mix == 0) s.active = false;
}

void Equalizer::processFrame(double* frame) {
    if (tick_ == 0)
        for (auto& s : slots_) update(s);
    tick_ = (tick_ + 1) % kControlInterval;
    for (auto& s : slots_) {
        if (!s.active) continue;
        const double goal = (s.target.enabled && s.type == s.target.type) ? 1.0 : 0.0;
        if (s.mix < goal) s.mix = std::min(goal, s.mix + mixStep_);
        else if (s.mix > goal) s.mix = std::max(goal, s.mix - mixStep_);
        for (int ch = 0; ch < channels_; ++ch) {
            double y = frame[ch];
            for (int k = 0; k < s.c.count; ++k) y = s.z[ch][k].process(s.c.s[k], y);
            frame[ch] += s.mix * (y - frame[ch]);
        }
    }
}

// ---------------------------------------------------------------- Dynamics

void Dynamics::prepare(double fs) {
    fs_ = fs;
    compGr_ = gateGr_ = makeup_ = det_ = 0;
    hold_ = 0;
    detRelease_ = onePole(10, fs);
    makeupSmooth_ = onePole(20, fs);
    setParams(p_);
}

void Dynamics::setParams(const Params& p) {
    p_ = p;
    compA_ = onePole(p.compAttackMs, fs_);
    compR_ = onePole(p.compReleaseMs, fs_);
    gateA_ = onePole(p.gateAttackMs, fs_);
    gateR_ = onePole(p.gateReleaseMs, fs_);
    holdLength_ = static_cast<int>(p.gateHoldMs * 0.001 * fs_);
}

void Dynamics::processFrame(double* frame, int channels) {
    double peak = 0;
    for (int ch = 0; ch < channels; ++ch) peak = std::max(peak, std::abs(frame[ch]));
    det_ = peak > det_ ? peak : det_ + (peak - det_) * detRelease_;
    if (!p_.compOn && !p_.gateOn && compGr_ == 0 && gateGr_ == 0 && makeup_ == 0) return;
    const double level = linToDb(det_);

    double gateTarget = 0;
    if (p_.gateOn) {
        if (level >= p_.gateThresholdDb) hold_ = holdLength_;
        else if (hold_ > 0) --hold_;
        else gateTarget = std::min(80.0, (p_.gateThresholdDb - level) * (p_.gateRatio - 1));
    }
    approach(gateGr_, gateTarget, gateTarget < gateGr_ ? gateA_ : gateR_);

    double compTarget = 0, makeupTarget = 0;
    if (p_.compOn) {
        const double over = level - p_.compThresholdDb, knee = p_.compKneeDb, slope = 1 - 1 / p_.compRatio;
        if (knee > 0 && std::abs(over) < knee / 2) compTarget = slope * (over + knee / 2) * (over + knee / 2) / (2 * knee);
        else if (over > 0) compTarget = slope * over;
        makeupTarget = p_.compMakeupDb + (p_.compAutoMakeup ? -p_.compThresholdDb * slope * 0.5 : 0);
    }
    approach(compGr_, compTarget, compTarget > compGr_ ? compA_ : compR_);
    approach(makeup_, makeupTarget, makeupSmooth_);

    const double gain = dbToLin(makeup_ - compGr_ - gateGr_);
    for (int ch = 0; ch < channels; ++ch) frame[ch] *= gain;
}

// ---------------------------------------------------------------- Limiter

void Limiter::prepare(double fs, int channels) {
    fs_ = fs;
    channels_ = std::clamp(channels, 1, kMaxChannels);
    window_ = std::max(2, static_cast<int>(std::lround(fs * 0.002)));
    delay_ = window_ - 1 + kDetectorDelay;
    line_.assign(static_cast<size_t>(delay_ + 1) * channels_, 0.0);
    minVal_.assign(window_ + 1, 1.0);
    minIdx_.assign(window_ + 1, 0);
    box_.assign(window_, 1.0);
    linePos_ = boxPos_ = head_ = tail_ = 0;
    n_ = 0;
    boxSum_ = window_;
    held_ = applied_ = 1;
    smooth_ = onePole(10, fs);
    std::memset(history_, 0, sizeof history_);
    std::memset(histPos_, 0, sizeof histPos_);
    for (int p = 0; p < kPhases; ++p) {
        double sum = 0;
        for (int k = 0; k < kTaps; ++k) {
            const double t = k - kDetectorDelay + p / double(kPhases);
            const double sinc = t == 0 ? 1 : std::sin(kPi * t) / (kPi * t);
            const double window = 0.5 + 0.5 * std::cos(kPi * t / (kDetectorDelay + 1));
            fir_[p][k] = sinc * window;
            sum += fir_[p][k];
        }
        for (int k = 0; k < kTaps; ++k) fir_[p][k] /= sum;
    }
    primed_ = false;
}

void Limiter::setParams(const Params& p) {
    on_ = p.limiterOn != 0;
    truePeak_ = p.limiterTruePeak != 0;
    driveTarget_ = on_ ? dbToLin(p.limiterDriveDb) : 1;
    ceilingTarget_ = dbToLin(p.limiterCeilingDb);
    release_ = onePole(p.limiterReleaseMs, fs_);
    if (!primed_) { drive_ = driveTarget_; ceiling_ = ceilingTarget_; primed_ = true; }
}

double Limiter::detectPeak(int ch, double x, bool truePeak) {
    int& pos = histPos_[ch];
    pos = (pos + 1) % kTaps;
    history_[ch][pos] = x;
    double peak = std::abs(history_[ch][(pos + kTaps - kDetectorDelay) % kTaps]);
    if (truePeak)
        for (int p = 1; p < kPhases; ++p) {
            double y = 0;
            for (int k = 0, i = pos; k < kTaps; ++k, i = i ? i - 1 : kTaps - 1) y += fir_[p][k] * history_[ch][i];
            peak = std::max(peak, std::abs(y));
        }
    return peak;
}

void Limiter::processFrame(double* frame) {
    approach(drive_, driveTarget_, smooth_);
    approach(ceiling_, ceilingTarget_, smooth_);
    const int length = delay_ + 1;
    double peak = 0;
    for (int ch = 0; ch < channels_; ++ch) {
        const double x = frame[ch] * drive_;
        line_[static_cast<size_t>(linePos_) * channels_ + ch] = x;
        peak = std::max(peak, detectPeak(ch, x, truePeak_));
    }
    const double wanted = on_ && peak > ceiling_ ? ceiling_ / peak : 1.0;

    // Sliding minimum over the look-ahead window (monotonic deque in a ring).
    const int cap = window_ + 1;
    while (head_ != tail_ && minVal_[(tail_ + cap - 1) % cap] >= wanted) tail_ = (tail_ + cap - 1) % cap;
    minVal_[tail_] = wanted;
    minIdx_[tail_] = n_;
    tail_ = (tail_ + 1) % cap;
    while (minIdx_[head_] <= n_ - window_) head_ = (head_ + 1) % cap;
    const double lowest = minVal_[head_];
    ++n_;

    if (lowest < held_) held_ = lowest;
    else {
        held_ += (lowest - held_) * release_;
        if (lowest - held_ < 1e-6) held_ = lowest;
    }
    boxSum_ += held_ - box_[boxPos_];
    box_[boxPos_] = held_;
    boxPos_ = (boxPos_ + 1) % window_;
    if (boxPos_ == 0) { // cancel accumulated rounding
        boxSum_ = 0;
        for (double v : box_) boxSum_ += v;
    }
    applied_ = std::min(1.0, boxSum_ / window_);
    if (applied_ > 1 - 1e-9) applied_ = 1;

    const int readPos = (linePos_ + 1) % length;
    for (int ch = 0; ch < channels_; ++ch) {
        double y = line_[static_cast<size_t>(readPos) * channels_ + ch] * applied_;
        if (on_) y = std::clamp(y, -ceiling_, ceiling_);
        frame[ch] = y;
    }
    linePos_ = readPos;
}

// ---------------------------------------------------------------- Processor

void Processor::prepare(double sampleRate, int channels) {
    fs_ = sampleRate;
    channels_ = std::clamp(channels, 1, kMaxChannels);
    eq_.prepare(fs_, channels_);
    dyn_.prepare(fs_);
    limiter_.prepare(fs_, channels_);
    tpMeter_.prepare(fs_, std::min(channels_, 2));
    loudness_.prepare(fs_, channels_);
    conv_.prepare(fs_);
    dry_.assign(static_cast<size_t>(limiter_.latency() + 1) * channels_, 0.0);
    dryPos_ = 0;
    smooth_ = onePole(12, fs_);
    meterDecay_ = std::exp(-1.0 / (0.3 * fs_));
    peakIn_[0] = peakIn_[1] = peakOut_[0] = peakOut_[1] = ms_[0] = ms_[1] = cross_ = tp_ = 0;
    meters_ = Meters{};
    meters_.sampleRate = static_cast<float>(fs_);
    meters_.channels = static_cast<uint32_t>(channels_);
    meters_.lufsMomentary = meters_.lufsShort = meters_.lufsIntegrated = LoudnessMeter::kSilence;
    primed_ = false;
    setParams(p_);
}

void Processor::setParams(const Params& in) {
    p_ = sanitise(in);
    eq_.setParams(p_);
    dyn_.setParams(p_);
    limiter_.setParams(p_);
    conv_.setParams(p_.convOn != 0, dbToLin(p_.convGainDb));
    t_.pre = dbToLin(p_.preampDb);
    t_.master = p_.masterDb <= -96 ? 0 : dbToLin(p_.masterDb);
    t_.mid = dbToLin(p_.midDb);
    t_.side = dbToLin(p_.sideDb);
    t_.width = p_.width;
    t_.left = p_.balance > 0 ? 1 - p_.balance : 1;
    t_.right = p_.balance < 0 ? 1 + p_.balance : 1;
    t_.swap = p_.swapChannels ? 1 : 0;
    t_.mono = p_.mono ? 1 : 0;
    t_.wet = p_.bypass ? 0 : 1;
    if (!primed_) { g_ = t_; primed_ = true; }
}

void Processor::process(const float* in, float* out, int frames) {
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(csr | 0x8040); // flush-to-zero, denormals-are-zero
    const int length = limiter_.latency() + 1;
    double frame[kMaxChannels];
    for (int n = 0; n < frames; ++n) {
        approach(g_.pre, t_.pre, smooth_);       approach(g_.master, t_.master, smooth_);
        approach(g_.mid, t_.mid, smooth_);       approach(g_.side, t_.side, smooth_);
        approach(g_.width, t_.width, smooth_);   approach(g_.left, t_.left, smooth_);
        approach(g_.right, t_.right, smooth_);   approach(g_.swap, t_.swap, smooth_);
        approach(g_.mono, t_.mono, smooth_);     approach(g_.wet, t_.wet, smooth_);

        for (int ch = 0; ch < channels_; ++ch) {
            double x = in[n * channels_ + ch];
            if (!std::isfinite(x)) { x = 0; ++meters_.nonFinite; }
            dry_[static_cast<size_t>(dryPos_) * channels_ + ch] = x;
            if (ch < 2) peakIn_[ch] = std::max(std::abs(x), peakIn_[ch] * meterDecay_);
            frame[ch] = x * g_.pre;
        }
        eq_.processFrame(frame);
        conv_.processFrame(frame, channels_);
        dyn_.processFrame(frame, channels_);
        if (channels_ >= 2) {
            double l = frame[0], r = frame[1];
            if (g_.mid != 1 || g_.side != 1 || g_.width != 1) {
                const double m = 0.5 * (l + r) * g_.mid, s = 0.5 * (l - r) * g_.side * g_.width;
                l = m + s;
                r = m - s;
            }
            const double sl = l + g_.swap * (r - l), sr = r + g_.swap * (l - r);
            const double mono = 0.5 * (sl + sr);
            frame[0] = (sl + g_.mono * (mono - sl)) * g_.left;
            frame[1] = (sr + g_.mono * (mono - sr)) * g_.right;
        }
        for (int ch = 0; ch < channels_; ++ch) frame[ch] *= g_.master;
        limiter_.processFrame(frame);

        const int readPos = (dryPos_ + 1) % length;
        for (int ch = 0; ch < channels_; ++ch) {
            const double dry = dry_[static_cast<size_t>(readPos) * channels_ + ch];
            double y = dry + g_.wet * (frame[ch] - dry);
            if (!std::isfinite(y)) { // unstable state: restart the filters, emit silence
                y = 0;
                eq_.prepare(fs_, channels_);
                eq_.setParams(p_);
                dyn_.prepare(fs_);
                conv_.reset();
            }
            out[n * channels_ + ch] = static_cast<float>(y);
            if (ch < 2) {
                peakOut_[ch] = std::max(std::abs(y), peakOut_[ch] * meterDecay_);
                ms_[ch] += (y * y - ms_[ch]) * (1 - meterDecay_);
                tp_ = std::max(tpMeter_.detectPeak(ch, y, true), tp_ * meterDecay_);
            }
            frame[ch] = y;
        }
        loudness_.processFrame(frame);
        if (channels_ >= 2) cross_ += (frame[0] * frame[1] - cross_) * (1 - meterDecay_);
        dryPos_ = readPos;
    }
    for (int ch = 0; ch < 2; ++ch) {
        const int src = std::min(ch, channels_ - 1);
        meters_.inPeak[ch] = static_cast<float>(peakIn_[src]);
        meters_.outPeak[ch] = static_cast<float>(peakOut_[src]);
        meters_.outRms[ch] = static_cast<float>(std::sqrt(ms_[src]));
    }
    const double norm = std::sqrt(ms_[0] * ms_[1]);
    meters_.correlation = static_cast<float>(channels_ < 2 ? 1 : norm > 1e-12 ? std::clamp(cross_ / norm, -1.0, 1.0) : 0);
    meters_.truePeak = static_cast<float>(tp_);
    meters_.compReductionDb = static_cast<float>(dyn_.compReductionDb());
    meters_.gateReductionDb = static_cast<float>(dyn_.gateReductionDb());
    meters_.limiterReductionDb = static_cast<float>(limiter_.reductionDb());
    meters_.lufsMomentary = loudness_.momentary();
    meters_.lufsShort = loudness_.shortTerm();
    meters_.lufsIntegrated = loudness_.integrated();
    meters_.irTaps = static_cast<uint32_t>(conv_.taps());
    meters_.irTruncated = conv_.truncated() ? 1 : 0;
    ++meters_.blocks;
    _mm_setcsr(csr);
}

double eqResponseDb(const Params& in, double fs, double freq, int band) {
    const Params p = sanitise(in);
    double db = band < 0 ? p.preampDb : 0;
    for (int i = 0; i < kMaxBands; ++i) {
        const Band& b = p.bands[i];
        if (!b.enabled || (band >= 0 && band != i)) continue;
        const BandCoeffs c = designBand(static_cast<FilterType>(b.type), fs, b.freq, b.gainDb, b.q);
        for (int k = 0; k < c.count; ++k) db += linToDb(std::abs(response(c.s[k], fs, freq)));
    }
    return db;
}

} // namespace amp
