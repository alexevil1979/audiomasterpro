// WAV import and the validated impulse-response file that the APO loads from the state directory.
#pragma once
#include <cstdio>
#include <memory>
#include "../dsp/Convolver.h"
#include "Shared.h"

namespace amp {

constexpr uint32_t kIrMagic = 0x31524941;      // "AIR1"
constexpr uint32_t kMaxIrSourceFrames = 262144; // before resampling
constexpr long long kMaxWavBytes = 16 * 1024 * 1024;

struct IrHeader { uint32_t magic, channels, sampleRate, frames; };

enum IrError { kIrOk = 0, kIrRead, kIrFormat, kIrChannels, kIrTooLong, kIrContent, kIrWrite };

inline bool readWholeFile(const std::wstring& path, std::vector<uint8_t>& data, long long limit) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart <= limit;
    if (ok) {
        data.resize(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        ok = ReadFile(f, data.data(), static_cast<DWORD>(data.size()), &read, nullptr) && read == data.size();
    }
    CloseHandle(f);
    return ok;
}

// PCM 16/24/32-bit and IEEE float 32/64-bit, mono or stereo.
inline IrError parseWav(const std::vector<uint8_t>& d, Impulse& out) {
    auto u16 = [&](size_t at) { uint16_t v; memcpy(&v, &d[at], 2); return v; };
    auto u32 = [&](size_t at) { uint32_t v; memcpy(&v, &d[at], 4); return v; };
    if (d.size() < 12 || memcmp(d.data(), "RIFF", 4) || memcmp(&d[8], "WAVE", 4)) return kIrFormat;
    uint16_t tag = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    size_t data = 0, dataSize = 0;
    for (size_t at = 12; at + 8 <= d.size();) {
        const size_t size = u32(at + 4), body = at + 8;
        if (size > d.size() - body) return kIrFormat;
        if (!memcmp(&d[at], "fmt ", 4) && size >= 16) {
            tag = u16(body);
            channels = u16(body + 2);
            rate = u32(body + 4);
            bits = u16(body + 14);
            if (tag == 0xFFFE && size >= 40) tag = u16(body + 24); // WAVE_FORMAT_EXTENSIBLE
        } else if (!memcmp(&d[at], "data", 4)) {
            data = body;
            dataSize = size;
        }
        at = body + size + (size & 1);
    }
    const bool pcm = tag == 1 && (bits == 16 || bits == 24 || bits == 32), real = tag == 3 && (bits == 32 || bits == 64);
    if (!data || (!pcm && !real) || rate < 8000 || rate > 384000) return kIrFormat;
    if (channels != 1 && channels != 2) return kIrChannels;
    const size_t bytes = bits / 8, frames = dataSize / (bytes * channels);
    if (!frames) return kIrContent;
    if (frames > kMaxIrSourceFrames) return kIrTooLong;
    out = Impulse{};
    out.sampleRate = rate;
    for (int ch = 0; ch < channels; ++ch) out.channel[ch].resize(frames);
    double energy = 0;
    for (size_t i = 0; i < frames; ++i)
        for (int ch = 0; ch < channels; ++ch) {
            const uint8_t* p = &d[data + (i * channels + ch) * bytes];
            double v = 0;
            if (real && bits == 32) { float f; memcpy(&f, p, 4); v = f; }
            else if (real) memcpy(&v, p, 8);
            else if (bits == 16) { int16_t s; memcpy(&s, p, 2); v = s / 32768.0; }
            else if (bits == 24) v = static_cast<int32_t>(static_cast<uint32_t>(p[0]) << 8 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 24) / 2147483648.0;
            else { int32_t s; memcpy(&s, p, 4); v = s / 2147483648.0; }
            if (!std::isfinite(v) || std::abs(v) > 64) return kIrContent;
            out.channel[ch][i] = static_cast<float>(v);
            energy += v * v;
        }
    return energy > 1e-20 ? kIrOk : kIrContent;
}

inline std::wstring irPath(unsigned long long id) {
    wchar_t name[40];
    swprintf_s(name, L"\\ir_%016llx.bin", id);
    return stateDirectory() + name;
}

inline bool saveImpulse(const Impulse& ir, unsigned long long& id) {
    IrHeader h{kIrMagic, ir.channel[1].empty() ? 1u : 2u, static_cast<uint32_t>(ir.sampleRate), static_cast<uint32_t>(ir.channel[0].size())};
    std::vector<uint8_t> blob(sizeof h);
    memcpy(blob.data(), &h, sizeof h);
    for (uint32_t ch = 0; ch < h.channels; ++ch) {
        const auto* p = reinterpret_cast<const uint8_t*>(ir.channel[ch].data());
        blob.insert(blob.end(), p, p + h.frames * sizeof(float));
    }
    id = 14695981039346656037ull; // FNV-1a over the content
    for (uint8_t b : blob) id = (id ^ b) * 1099511628211ull;
    if (!id) id = 1;
    CreateDirectoryW(stateDirectory().c_str(), nullptr);
    const std::wstring path = irPath(id), tmp = path + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(f, blob.data(), static_cast<DWORD>(blob.size()), &written, nullptr) && written == blob.size();
    CloseHandle(f);
    return ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

// The directory is writable by ordinary users, so everything is checked again here.
inline bool loadImpulse(unsigned long long id, Impulse& out) {
    std::vector<uint8_t> d;
    if (!readWholeFile(irPath(id), d, sizeof(IrHeader) + 2ll * kMaxIrSourceFrames * sizeof(float))) return false;
    IrHeader h;
    if (d.size() < sizeof h) return false;
    memcpy(&h, d.data(), sizeof h);
    if (h.magic != kIrMagic || (h.channels != 1 && h.channels != 2) || h.sampleRate < 8000 || h.sampleRate > 384000 ||
        !h.frames || h.frames > kMaxIrSourceFrames || d.size() != sizeof h + static_cast<size_t>(h.frames) * h.channels * sizeof(float))
        return false;
    out = Impulse{};
    out.sampleRate = h.sampleRate;
    for (uint32_t ch = 0; ch < h.channels; ++ch) {
        out.channel[ch].resize(h.frames);
        memcpy(out.channel[ch].data(), &d[sizeof h + static_cast<size_t>(ch) * h.frames * sizeof(float)], h.frames * sizeof(float));
        for (float v : out.channel[ch])
            if (!std::isfinite(v) || std::abs(v) > 64) return false;
    }
    return true;
}

// Builds a convolver for the stream rate. Id 0 gives the empty convolver; nullptr means unusable.
inline Convolver* buildConvolver(unsigned long long id, double rate) {
    try {
        if (!id) return new Convolver(Impulse{}, 0);
        Impulse source;
        if (!loadImpulse(id, source)) return nullptr;
        return new Convolver(resample(source, rate), id);
    } catch (...) {
        return nullptr;
    }
}

// Highest magnitude of the response in dB, used to choose a gain that cannot clip a steady tone.
inline double peakResponseDb(const Impulse& ir) {
    const size_t longest = std::max(ir.channel[0].size(), ir.channel[1].size());
    size_t n = 8192;
    while (n < longest * 2) n *= 2;
    double peak = 0;
    for (const auto& h : ir.channel) {
        if (h.empty()) continue;
        std::vector<std::complex<double>> a(n);
        std::copy(h.begin(), h.end(), a.begin());
        for (size_t i = 1, j = 0; i < n; ++i) {
            size_t bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) std::swap(a[i], a[j]);
        }
        for (size_t len = 2; len <= n; len <<= 1)
            for (size_t k = 0; k < len / 2; ++k) {
                const auto w = std::polar(1.0, -2 * kPi * static_cast<double>(k) / static_cast<double>(len));
                for (size_t i = 0; i < n; i += len) {
                    const auto u = a[i + k], v = a[i + k + len / 2] * w;
                    a[i + k] = u + v;
                    a[i + k + len / 2] = u - v;
                }
            }
        for (const auto& v : a) peak = std::max(peak, std::abs(v));
    }
    return linToDb(peak);
}

} // namespace amp
