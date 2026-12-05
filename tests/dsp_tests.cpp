// Measures the processed signal, not just the formulas.
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <vector>
#include "../src/dsp/Processor.h"
#include "../src/ipc/Shared.h"

using namespace amp;

static int failures = 0, checks = 0;
#define CHECK(cond, ...) do { ++checks; if (!(cond)) { ++failures; std::printf("FAIL %s:%d  ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static Params clean() { Params p = defaultParams(); p.limiterOn = 0; return p; }

static std::vector<float> sine(double fs, double f, double amplitude, int frames, double phase = 0) {
    std::vector<float> v(frames * 2);
    for (int i = 0; i < frames; ++i) v[2 * i] = v[2 * i + 1] = static_cast<float>(amplitude * std::sin(2 * kPi * f * i / fs + phase));
    return v;
}

static std::vector<float> run(const Params& p, double fs, const std::vector<float>& in, int block = 480) {
    Processor proc;
    proc.setParams(p);
    proc.prepare(fs, 2);
    std::vector<float> out(in.size());
    const int frames = static_cast<int>(in.size() / 2);
    for (int i = 0; i < frames; i += block)
        proc.process(in.data() + 2 * i, out.data() + 2 * i, std::min(block, frames - i));
    return out;
}

static double rms(const std::vector<float>& v, int channel, int from) {
    double s = 0;
    int n = 0;
    for (size_t i = from; i < v.size() / 2; ++i, ++n) s += double(v[2 * i + channel]) * v[2 * i + channel];
    return std::sqrt(s / n);
}

static double gainDb(const Params& p, double fs, double f, double amplitude = 0.1) {
    const int frames = static_cast<int>(fs);
    const auto in = sine(fs, f, amplitude, frames);
    return linToDb(rms(run(p, fs, in), 0, frames / 2) / rms(in, 0, frames / 2));
}

static void transparency() {
    std::mt19937 rng(1);
    std::uniform_real_distribution<float> d(-0.99f, 0.99f);
    std::vector<float> in(96000);
    for (auto& x : in) x = d(rng);
    for (double fs : {44100.0, 48000.0, 96000.0, 192000.0}) {
        for (int bypass : {0, 1}) {
            Params p = defaultParams(); // flat EQ, safety limiter armed
            p.bypass = bypass;
            if (bypass) { p.bands[0] = {1, 0, 1000, 12, 1}; p.mono = 1; }
            Processor proc;
            proc.setParams(p);
            proc.prepare(fs, 2);
            std::vector<float> out(in.size());
            proc.process(in.data(), out.data(), static_cast<int>(in.size() / 2));
            const size_t lat = proc.latencyFrames() * 2;
            size_t different = 0;
            for (size_t i = lat; i < in.size(); ++i) different += out[i] != in[i - lat];
            CHECK(different == 0, "fs %.0f bypass %d: %zu samples differ", fs, bypass, different);
            CHECK(proc.latencyFrames() < fs * 0.0025, "latency %d", proc.latencyFrames());
        }
    }
}

static void filtersMatchResponse() {
    for (double fs : {44100.0, 48000.0, 96000.0, 192000.0})
        for (int type = 0; type < static_cast<int>(FilterType::Count); ++type) {
            Params p = clean();
            p.bands[3] = {1, type, 1000, 9, 1.4};
            for (double f : {100.0, 700.0, 1500.0, 8000.0}) {
                const double expected = eqResponseDb(p, fs, f, -1);
                if (expected < -50) continue;
                const double got = gainDb(p, fs, f);
                CHECK(std::abs(got - expected) < 0.05, "fs %.0f type %d f %.0f: got %.3f expected %.3f", fs, type, f, got, expected);
            }
        }
}

static void filterShapes() {
    Params p = clean();
    auto at = [&](FilterType t, double f) { p.bands[0] = {1, static_cast<int>(t), 1000, 12, 0.707}; return eqResponseDb(p, 48000, f, -1); };
    CHECK(std::abs(at(FilterType::Peak, 1000) - 12) < 0.01, "peak centre");
    CHECK(std::abs(at(FilterType::LowShelf, 20) - 12) < 0.1 && std::abs(at(FilterType::LowShelf, 20000)) < 0.1, "low shelf");
    CHECK(std::abs(at(FilterType::HighShelf, 20000) - 12) < 0.1 && std::abs(at(FilterType::HighShelf, 20)) < 0.1, "high shelf");
    CHECK(std::abs(at(FilterType::LowPass, 1000) + 3.01) < 0.05, "low pass corner");
    CHECK(std::abs(at(FilterType::HighPass, 1000) + 3.01) < 0.05, "high pass corner");
    CHECK(at(FilterType::Notch, 1000) < -60, "notch");
    CHECK(std::abs(at(FilterType::BandPass, 1000)) < 0.01, "band pass");
    CHECK(std::abs(at(FilterType::AllPass, 123)) < 1e-6 && std::abs(at(FilterType::AllPass, 5000)) < 1e-6, "all pass");
    CHECK(std::abs(at(FilterType::Tilt, 20) + 6) < 0.2 && std::abs(at(FilterType::Tilt, 22000) - 6) < 0.2, "tilt");
}

static void noClicks() {
    // Slam every parameter mid-stream on a quiet sine; the sample-to-sample step must stay small.
    const double fs = 48000;
    const auto in = sine(fs, 100, 0.1, 48000);
    Processor proc;
    proc.setParams(clean());
    proc.prepare(fs, 2);
    std::vector<float> out(in.size());
    Params a = clean(), b = clean();
    b.bands[0] = {1, 0, 100, 18, 2}; b.bands[1] = {1, static_cast<int>(FilterType::HighPass), 40, 0, 0.7};
    b.preampDb = -6; b.masterDb = -3; b.mono = 1; b.compOn = 1; b.balance = 0.5;
    Params c = b;
    c.bands[1].type = static_cast<int>(FilterType::LowShelf);
    for (int i = 0, k = 0; i < 48000; i += 480, ++k) {
        if (k == 20) proc.setParams(b);
        if (k == 40) proc.setParams(c);
        if (k == 60) { Params d = c; d.bypass = 1; proc.setParams(d); }
        if (k == 80) proc.setParams(a);
        proc.process(in.data() + 2 * i, out.data() + 2 * i, 480);
    }
    double worst = 0;
    for (int i = 2; i < 48000; ++i) worst = std::max(worst, std::abs(double(out[2 * i]) - out[2 * (i - 1)]));
    // Largest steady-state signal is below 0.8 at 100 Hz: its natural step is about 0.0105.
    CHECK(worst < 0.02, "largest step %.4f", worst);
}

static void limiter() {
    const double fs = 48000;
    for (int truePeak : {0, 1}) {
        Params p = defaultParams();
        p.limiterTruePeak = truePeak; p.limiterCeilingDb = -1; p.preampDb = 18;
        std::mt19937 rng(7);
        std::uniform_real_distribution<float> d(-1.f, 1.f);
        std::vector<float> in(96000);
        for (auto& x : in) x = d(rng) * (rng() % 500 == 0 ? 1.f : 0.2f);
        const auto out = run(p, fs, in);
        double peak = 0;
        for (float x : out) peak = std::max(peak, std::abs(double(x)));
        CHECK(peak <= dbToLin(-1) + 1e-6, "sample peak %.4f", linToDb(peak));
    }
    // fs/4 sine at 45 degrees: sample peaks sit 3 dB below the true peak.
    Params p = defaultParams();
    p.limiterTruePeak = 1; p.limiterCeilingDb = -1;
    const auto out = run(p, fs, sine(fs, 12000, 1.0, 48000, kPi / 4));
    Limiter meter;
    meter.prepare(fs, 2);
    double tp = 0;
    for (int i = 0; i < 48000; ++i) { const double v = meter.detectPeak(0, out[2 * i], true); if (i > 24000) tp = std::max(tp, v); }
    CHECK(std::abs(linToDb(tp) + 1) < 0.2, "true peak %.3f dB", linToDb(tp));
}

static void dynamicsAndStereo() {
    Params p = clean();
    p.compOn = 1; p.compThresholdDb = -20; p.compRatio = 4; p.compKneeDb = 0; p.compAttackMs = 1; p.compReleaseMs = 500;
    // -8 dBFS: 12 dB over threshold at 4:1 gives 9 dB of reduction (peak detector).
    const double comp = gainDb(p, 48000, 1000, dbToLin(-8));
    CHECK(std::abs(comp + 9) < 0.6, "compressor %.2f dB", comp);
    CHECK(std::abs(gainDb(p, 48000, 1000, dbToLin(-30))) < 0.05, "compressor below threshold");

    p = clean();
    p.gateOn = 1; p.gateThresholdDb = -40; p.gateRatio = 10;
    CHECK(gainDb(p, 48000, 1000, dbToLin(-60)) < -60, "gate closes");
    CHECK(std::abs(gainDb(p, 48000, 1000, dbToLin(-20))) < 0.05, "gate open");

    std::vector<float> in(9600, 0.f);
    for (size_t i = 0; i < in.size(); i += 2) in[i] = 0.5f; // left only
    p = clean(); p.mono = 1;
    auto out = run(p, 48000, in);
    CHECK(out[9000] == 0.25f && out[9001] == 0.25f, "mono");
    p = clean(); p.swapChannels = 1;
    out = run(p, 48000, in);
    CHECK(out[9000] == 0.f && out[9001] == 0.5f, "swap");
    p = clean(); p.width = 0;
    out = run(p, 48000, in);
    CHECK(std::abs(out[9000] - out[9001]) < 1e-6f, "width 0");
    p = clean(); p.balance = 1;
    out = run(p, 48000, in);
    CHECK(out[9000] == 0.f, "balance");
}

static void loudness() {
    // EBU Tech 3341: stereo 1 kHz sine at -23 dBFS peak reads -23 LUFS.
    for (double fs : {44100.0, 48000.0, 96000.0}) {
        Processor proc;
        proc.setParams(clean());
        proc.prepare(fs, 2);
        auto feed = [&](double db, double seconds) {
            auto v = sine(fs, 1000, dbToLin(db), static_cast<int>(fs * seconds));
            proc.process(v.data(), v.data(), static_cast<int>(v.size() / 2));
        };
        feed(-23, 5);
        const Meters& m = proc.meters();
        CHECK(std::abs(m.lufsMomentary + 23) < 0.1 && std::abs(m.lufsShort + 23) < 0.1 && std::abs(m.lufsIntegrated + 23) < 0.1,
              "fs %.0f LUFS %.2f %.2f %.2f", fs, m.lufsMomentary, m.lufsShort, m.lufsIntegrated);
        feed(-60, 20); // below the relative gate: integrated loudness must not move
        CHECK(std::abs(m.lufsIntegrated + 23) < 0.2 && std::abs(m.lufsShort + 60) < 0.1, "gating %.2f %.2f", m.lufsIntegrated, m.lufsShort);
        proc.resetLoudness();
        feed(-33, 5);
        CHECK(std::abs(m.lufsIntegrated + 33) < 0.2, "after reset %.2f", m.lufsIntegrated);
    }
}

static void robustness() {
    Params p = defaultParams();
    p.preampDb = std::numeric_limits<double>::quiet_NaN();
    for (int i = 0; i < kMaxBands; ++i) p.bands[i] = {1, i % 99 - 3, 1e9, std::numeric_limits<double>::infinity(), -5};
    auto in = sine(48000, 440, 0.5, 4800);
    in[100] = std::numeric_limits<float>::quiet_NaN();
    in[301] = std::numeric_limits<float>::infinity();
    for (float x : run(p, 48000, in)) if (!std::isfinite(x)) { CHECK(false, "non-finite output"); break; }

    Params q = defaultParams();
    for (int i = 0; i < kMaxBands; ++i) q.bands[i] = {1, 0, 30.0 * std::pow(1.22, i), (i % 2) ? 6.0 : -6.0, 4};
    const auto a = sine(48000, 440, 0.3, 4800);
    CHECK(run(q, 48000, a, 64) == run(q, 48000, a, 1024), "output depends on block size");

    Params saved = defaultParams(), loaded{};
    saved.bands[5] = {1, 2, 4321, -3.5, 2};
    CHECK(saveState(saved) && loadState(loaded) && std::memcmp(&saved, &loaded, sizeof saved) == 0, "state round trip");
}

static void performance() {
    Params p = defaultParams();
    for (int i = 0; i < kMaxBands; ++i) p.bands[i] = {1, 0, 30.0 * std::pow(1.22, i), 3, 2};
    p.compOn = p.gateOn = p.limiterTruePeak = 1;
    const auto in = sine(48000, 440, 0.3, 480000);
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    run(p, 48000, in);
    QueryPerformanceCounter(&b);
    const double seconds = double(b.QuadPart - a.QuadPart) / f.QuadPart;
    std::printf("32 bands + dynamics + true-peak limiter, 48 kHz stereo: %.2f%% of one core\n", seconds / 10 * 100);
    CHECK(seconds < 3, "too slow: %.2f s for 10 s of audio", seconds);
}

int main() {
    transparency();
    filtersMatchResponse();
    filterShapes();
    noClicks();
    limiter();
    dynamicsAndStereo();
    loudness();
    robustness();
    performance();
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
