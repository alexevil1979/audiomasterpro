// Cross-process channel between the UI and the APO inside audiodg.exe:
// a named shared-memory block (live control and metering) plus a state file (survives reboot).
#pragma once
#include <windows.h>
#include <sddl.h>
#include <shlobj.h>
#include <string>
#include "../dsp/Filters.h"

namespace amp {

constexpr uint32_t kScopeSize = 4096; // stereo frames kept for the phase scope
constexpr uint32_t kSharedMagic = 0x31504D41; // "AMP1"

struct SharedBlock {
    uint32_t magic, size;
    volatile LONG seq;          // seqlock around params: odd while the writer is inside
    volatile LONG loudnessReset; // UI increments to restart the integrated loudness
    Params params;
    Meters meters;
    volatile LONG spectrumWrite;
    float spectrum[kSpectrumSize]; // post-processing mono ring buffer
    volatile LONG scopeWrite;
    float scope[kScopeSize * 2];   // post-processing left/right ring buffer
};

inline std::wstring stateDirectory() {
    wchar_t buf[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"AMP_STATE_DIR", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return buf;
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_COMMON_APPDATA, nullptr, 0, buf)))
        return std::wstring(buf) + L"\\AudioMasterPro";
    return L"C:\\ProgramData\\AudioMasterPro";
}

// Endpoint GUID reduced to a safe, lower-case file/object name part. Empty means the common profile.
inline std::wstring deviceKey(const wchar_t* id) {
    std::wstring key;
    for (; id && *id && key.size() < 64; ++id) {
        const wchar_t c = *id >= L'A' && *id <= L'F' ? static_cast<wchar_t>(*id + 32) : *id;
        if (wcschr(L"0123456789abcdef-{}", c)) key += c;
    }
    return key;
}

inline std::wstring statePath(const std::wstring& device) {
    return stateDirectory() + (device.empty() ? L"\\state.bin" : L"\\state_" + device + L".bin");
}

// Tests set AMP_IPC_NAMESPACE so that they can never reach the engine that is playing the user's audio.
inline std::wstring mappingName(const wchar_t* scope, const std::wstring& device) {
    wchar_t space[32];
    const DWORD n = GetEnvironmentVariableW(L"AMP_IPC_NAMESPACE", space, 32);
    const bool isolated = n > 0 && n < 32;
    return std::wstring(scope) + L"\\AudioMasterPro.v3" + (isolated ? L"." + std::wstring(space) : L"") + (device.empty() ? L"" : L"." + device);
}

inline bool readState(const std::wstring& path, Params& p) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    Params tmp = defaultParams();
    DWORD read = 0;
    const bool ok = ReadFile(f, &tmp, sizeof tmp, &read, nullptr) && read >= offsetof(Params, convOn) && read <= sizeof tmp &&
                    tmp.version == kParamsVersion;
    CloseHandle(f);
    if (ok) p = sanitise(tmp);
    return ok;
}

// A device without a profile of its own uses the common one.
inline bool loadState(Params& p, const std::wstring& device = {}) {
    if (!device.empty() && readState(statePath(device), p)) return true;
    return readState(statePath({}), p);
}

inline bool saveState(const Params& p, const std::wstring& device = {}) {
    const std::wstring dir = stateDirectory(), path = statePath(device), tmp = path + L".tmp";
    CreateDirectoryW(dir.c_str(), nullptr);
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(f, &p, sizeof p, &written, nullptr) && written == sizeof p && FlushFileBuffers(f);
    CloseHandle(f);
    return ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

inline void writeParams(SharedBlock& b, const Params& p) {
    InterlockedIncrement(&b.seq);
    MemoryBarrier();
    b.params = p;
    MemoryBarrier();
    InterlockedIncrement(&b.seq);
}

// Never blocks: returns false if there is nothing new or the writer is active.
inline bool readParams(const SharedBlock& b, LONG& lastSeq, Params& out) {
    const LONG before = b.seq;
    if (before == lastSeq || (before & 1)) return false;
    MemoryBarrier();
    Params tmp = b.params;
    MemoryBarrier();
    if (b.seq != before) return false;
    out = tmp;
    lastSeq = before;
    return true;
}

class SharedChannel {
public:
    ~SharedChannel() { close(); }
    SharedBlock* get() const { return block_; }

    // APO side. audiodg can create Global\ objects; unprivileged test hosts fall back to Local\.
    bool create(const std::wstring& device = {}) {
        if (block_) return true;
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, FALSE};
        ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GA;;;SY)(A;;GA;;;LS)(A;;GA;;;OW)(A;;GRGW;;;IU)", SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr);
        bool existed = false;
        for (const wchar_t* scope : {L"Global", L"Local"}) {
            map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(SharedBlock), mappingName(scope, device).c_str());
            if (map_) { existed = GetLastError() == ERROR_ALREADY_EXISTS; break; }
        }
        LocalFree(sa.lpSecurityDescriptor);
        if (!map_ || !view()) return false;
        if (!existed || block_->magic != kSharedMagic) {
            Params p = defaultParams();
            loadState(p, device);
            writeParams(*block_, p);
            block_->size = sizeof(SharedBlock);
            block_->magic = kSharedMagic;
        }
        return true;
    }

    // UI side.
    bool open(const std::wstring& device = {}) {
        if (block_) return true;
        for (const wchar_t* scope : {L"Global", L"Local"}) {
            map_ = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, mappingName(scope, device).c_str());
            if (map_) break;
        }
        if (!map_ || !view()) return false;
        if (block_->magic != kSharedMagic || block_->size != sizeof(SharedBlock)) { close(); return false; }
        return true;
    }

    void close() {
        if (block_) UnmapViewOfFile(block_);
        if (map_) CloseHandle(map_);
        block_ = nullptr;
        map_ = nullptr;
    }

private:
    bool view() {
        block_ = static_cast<SharedBlock*>(MapViewOfFile(map_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(SharedBlock)));
        if (!block_) close();
        return block_ != nullptr;
    }
    HANDLE map_ = nullptr;
    SharedBlock* block_ = nullptr;
};

} // namespace amp
