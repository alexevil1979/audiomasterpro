// Measures the processed signal, not just the formulas.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <vector>
#include "../src/dsp/Processor.h"
#include "../src/ipc/ImpulseFile.h"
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

static Impulse randomImpulse(int taps, unsigned seed, double rate = 48000) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> d(-1.f, 1.f);
    Impulse ir;
    ir.sampleRate = rate;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < taps; ++i) ir.channel[ch].push_back(d(rng) * static_cast<float>(std::exp(-4.0 * i / taps)) / 20);
    return ir;
}

static std::vector<uint8_t> wav(int tag, int bits, int channels, uint32_t rate, const std::vector<double>& samples) {
    const int bytes = bits / 8;
    std::vector<uint8_t> d;
    auto raw = [&](const void* p, size_t n) { d.insert(d.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); };
    auto u32 = [&](uint32_t v) { raw(&v, 4); };
    auto u16 = [&](uint16_t v) { raw(&v, 2); };
    raw("RIFF", 4); u32(static_cast<uint32_t>(36 + samples.size() * bytes)); raw("WAVEfmt ", 8); u32(16);
    u16(static_cast<uint16_t>(tag)); u16(static_cast<uint16_t>(channels)); u32(rate); u32(rate * channels * bytes);
    u16(static_cast<uint16_t>(channels * bytes)); u16(static_cast<uint16_t>(bits)); raw("data", 4); u32(static_cast<uint32_t>(samples.size() * bytes));
    for (double v : samples) {
        if (tag == 3) { const float f = static_cast<float>(v); raw(&f, 4); }
        else { const int32_t s = static_cast<int32_t>(v * 2147483647.0); raw(reinterpret_cast<const uint8_t*>(&s) + 4 - bytes, bytes); }
    }
    return d;
}

static void convolution() {
    std::mt19937 rng(3);
    std::uniform_real_distribution<double> d(-0.5, 0.5);
    for (int taps : {1, 100, 128, 129, 256, 1000, 5000}) {
        const Impulse ir = randomImpulse(taps, taps);
        Convolver conv(ir, 1);
        std::vector<double> x[2], y[2];
        for (int i = 0; i < 7000; ++i) {
            double io[2] = {d(rng), d(rng)};
            x[0].push_back(io[0]); x[1].push_back(io[1]);
            conv.processFrame(io, 2);
            y[0].push_back(io[0]); y[1].push_back(io[1]);
        }
        double worst = 0;
        for (int ch = 0; ch < 2; ++ch)
            for (int n = 0; n < 7000; ++n) {
                double expected = 0;
                for (int k = 0; k <= std::min(n, taps - 1); ++k) expected += ir.channel[ch][k] * x[ch][n - k];
                worst = std::max(worst, std::abs(expected - y[ch][n]));
            }
        CHECK(worst < 2e-6, "taps %d: error %g against direct convolution", taps, worst);
    }

    // resampling keeps the frequency response: a 0.5 gain impulse stays -6 dB at any rate
    Impulse unit;
    unit.sampleRate = 48000;
    unit.channel[0].assign(257, 0.f);
    unit.channel[0][128] = 0.5f;
    for (double fs : {44100.0, 96000.0, 192000.0}) {
        Processor proc;
        Params p = clean();
        p.convOn = 1; p.irId = 1;
        proc.setParams(p);
        proc.prepare(fs, 2);
        proc.convolution().publish(new Convolver(resample(unit, fs), 1));
        const auto in = sine(fs, 1000, 0.2, static_cast<int>(fs));
        std::vector<float> out(in.size());
        proc.process(in.data(), out.data(), static_cast<int>(in.size() / 2));
        const double g = linToDb(rms(out, 0, static_cast<int>(fs) / 2) / rms(in, 0, static_cast<int>(fs) / 2));
        CHECK(std::abs(g + 6.02) < 0.05 && proc.latencyFrames() < fs * 0.0025, "fs %.0f resampled gain %.3f", fs, g);
    }
    CHECK(resample(randomImpulse(60000, 1), 192000).channel[0].size() == kMaxIrTaps && resample(randomImpulse(60000, 1), 192000).truncated, "truncation");

    // load, swap, remove and disable while a sine is playing: no clicks
    Processor proc;
    Params p = clean();
    proc.setParams(p);
    proc.prepare(48000, 2);
    const auto in = sine(48000, 100, 0.2, 96000);
    std::vector<float> out(in.size());
    auto kernel = [&](float gain, int delay) { Impulse k; k.channel[0].assign(delay + 1, 0.f); k.channel[0][delay] = gain; return new Convolver(k, 1); };
    for (int i = 0, n = 0; i < 96000; i += 480, ++n) {
        if (n == 20) { p.convOn = 1; proc.setParams(p); proc.convolution().publish(kernel(1.f, 200)); }
        if (n == 60) proc.convolution().publish(kernel(-0.8f, 700));
        if (n == 100) proc.convolution().publish(new Convolver(Impulse{}, 0));
        if (n == 130) proc.convolution().publish(kernel(0.5f, 3000));
        if (n == 170) { p.convOn = 0; proc.setParams(p); }
        proc.process(in.data() + 2 * i, out.data() + 2 * i, 480);
    }
    double worst = 0;
    for (int i = 1; i < 96000; ++i) worst = std::max(worst, std::abs(double(out[2 * i]) - out[2 * i - 2]));
    CHECK(worst < 0.012, "convolution changes: largest step %.4f", worst);

    Impulse parsed;
    const std::vector<double> two{0.5, -0.25, 0.125, 0.0};
    for (auto [tag, bits] : {std::pair{1, 16}, {1, 24}, {1, 32}, {3, 32}}) {
        const IrError e = parseWav(wav(tag, bits, 2, 44100, two), parsed);
        CHECK(e == kIrOk && parsed.channel[1].size() == 2 && std::abs(parsed.channel[0][0] - 0.5) < 1e-4 && std::abs(parsed.channel[1][0] + 0.25) < 1e-4, "wav %d/%d error %d", tag, bits, e);
    }
    CHECK(parseWav(wav(1, 16, 6, 48000, std::vector<double>(12, 0.1)), parsed) == kIrChannels, "six channels rejected");
    CHECK(parseWav(wav(1, 16, 1, 48000, std::vector<double>(100, 0.0)), parsed) == kIrContent, "silence rejected");
    CHECK(parseWav(wav(3, 32, 1, 48000, {std::numeric_limits<double>::quiet_NaN()}), parsed) == kIrContent, "NaN rejected");
    CHECK(parseWav(wav(1, 16, 1, 48000, std::vector<double>(kMaxIrSourceFrames + 1, 0.1)), parsed) == kIrTooLong, "too long rejected");
    const auto good = wav(1, 16, 1, 48000, {0.5, 0.1});
    for (size_t cut = 0; cut < good.size(); ++cut) parseWav(std::vector<uint8_t>(good.begin(), good.begin() + cut), parsed);
    for (int i = 0; i < 3000; ++i) { auto bad = good; bad[rng() % bad.size()] = static_cast<uint8_t>(rng()); parseWav(bad, parsed); }

    unsigned long long id = 0;
    Impulse stored = randomImpulse(500, 9), loaded;
    CHECK(saveImpulse(stored, id) && loadImpulse(id, loaded) && loaded.channel[1] == stored.channel[1], "impulse file round trip");
    HANDLE f = CreateFileW(irPath(id).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    SetFilePointer(f, 100, nullptr, FILE_BEGIN);
    SetEndOfFile(f);
    CloseHandle(f);
    CHECK(!loadImpulse(id, loaded) && !buildConvolver(id, 48000) && !buildConvolver(12345, 48000), "damaged or missing file refused");
    CHECK(std::abs(peakResponseDb(unit) + 6.02) < 0.05, "peak response");

    // state written by the previous release (without the convolution fields) still loads
    Params old = defaultParams(), read{};
    old.masterDb = -7;
    CHECK(saveState(old), "save");
    f = CreateFileW(statePath({}).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    SetFilePointer(f, static_cast<LONG>(offsetof(Params, convOn)), nullptr, FILE_BEGIN);
    SetEndOfFile(f);
    CloseHandle(f);
    CHECK(loadState(read) && read.masterDb == -7 && read.irId == 0 && !read.convOn, "old state file");

    Processor big;
    big.setParams(p = [] { Params q = clean(); q.convOn = 1; return q; }());
    big.prepare(48000, 2);
    big.convolution().publish(new Convolver(randomImpulse(kMaxIrTaps, 4), 1));
    auto load = sine(48000, 440, 0.2, 480000);
    LARGE_INTEGER freq, a, b;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&a);
    std::vector<double> blocks;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL); // the engine thread runs elevated too
    for (int i = 0; i < 480000; i += 480) {
        LARGE_INTEGER s, e;
        QueryPerformanceCounter(&s);
        big.process(load.data() + 2 * i, load.data() + 2 * i, 480);
        QueryPerformanceCounter(&e);
        blocks.push_back(double(e.QuadPart - s.QuadPart) / freq.QuadPart);
    }
    QueryPerformanceCounter(&b);
    const double seconds = double(b.QuadPart - a.QuadPart) / freq.QuadPart;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    std::sort(blocks.begin(), blocks.end());
    std::printf("65536-tap stereo convolution, 48 kHz: %.1f%% of one core; 10 ms blocks: median %.2f ms, 99th percentile %.2f ms, slowest %.2f ms\n",
                seconds * 10, blocks[blocks.size() / 2] * 1000, blocks[blocks.size() * 99 / 100] * 1000, blocks.back() * 1000);
    CHECK(seconds < 5, "convolution too slow: %.2f s", seconds);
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
    convolution();
    robustness();
    performance();
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
