// WAV の読み書き。読むのは 16 / 24 / 32 ビットの整数と 32 ビットの float、書くのは 32 ビットの float だけ
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

namespace scope {

// 全部をメモリに読むので、大きさと標本化周波数に上限を付ける
inline constexpr uintmax_t kMaxWavBytes = 512u * 1024 * 1024;
inline constexpr int kMaxWavRate = 768000;

struct Wav {
    int sampleRate = 0;
    std::vector<std::vector<float>> ch;
};

inline bool readWav(const std::filesystem::path& path, Wav& out, std::string& err) {
    std::error_code ec;
    const uintmax_t length = std::filesystem::file_size(path, ec);
    if (!ec && length > kMaxWavBytes) {
        err = "The WAV file is too large (512 MB at most)";
        return false;
    }
    std::ifstream f(path, std::ios::binary);
    if (ec || !f) {
        err = "Could not open the WAV file";
        return false;
    }
    const std::vector<char> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const auto u16 = [&](size_t p) { uint16_t v = 0; std::memcpy(&v, d.data() + p, 2); return v; };
    const auto u32 = [&](size_t p) { uint32_t v = 0; std::memcpy(&v, d.data() + p, 4); return v; };
    if (d.size() < 12 || std::memcmp(d.data(), "RIFF", 4) != 0 || std::memcmp(d.data() + 8, "WAVE", 4) != 0) {
        err = "Not a WAV file";
        return false;
    }
    int format = 0, channels = 0, bits = 0;
    for (size_t p = 12; p + 8 <= d.size();) {
        const size_t body = p + 8;
        const size_t size = std::min<size_t>(u32(p + 4), d.size() - body);
        if (std::memcmp(d.data() + p, "fmt ", 4) == 0 && size >= 16) {
            format = u16(body);
            channels = u16(body + 2);
            out.sampleRate = static_cast<int>(u32(body + 4));
            bits = u16(body + 14);
            if (format == 0xFFFE && size >= 26) format = u16(body + 24);
        } else if (std::memcmp(d.data() + p, "data", 4) == 0) {
            const bool known = (format == 1 && (bits == 16 || bits == 24 || bits == 32)) || (format == 3 && bits == 32);
            if (!known || channels < 1 || channels > 2 || out.sampleRate < 8000 || out.sampleRate > kMaxWavRate) {
                err = "Only mono or stereo WAV in 16, 24 or 32 bit is supported";
                return false;
            }
            const size_t bytes = static_cast<size_t>(bits) / 8;
            const size_t frames = size / (bytes * static_cast<size_t>(channels));
            out.ch.assign(static_cast<size_t>(channels), std::vector<float>(frames));
            const char* s = d.data() + body;
            for (size_t i = 0; i < frames; ++i) {
                for (auto& c : out.ch) {
                    if (format == 3) {
                        std::memcpy(&c[i], s, 4);
                    } else {
                        uint32_t v = 0;  // 上の桁にそろえる
                        std::memcpy(reinterpret_cast<char*>(&v) + (4 - bytes), s, bytes);
                        c[i] = static_cast<float>(static_cast<double>(static_cast<int32_t>(v)) / 2147483648.0);
                    }
                    s += bytes;
                }
            }
            if (frames == 0) err = "The WAV file is empty";
            return frames > 0;
        }
        p = body + size + (size & 1);
    }
    err = "The WAV file has no audio data";
    return false;
}

// 新しいファイルだけを作る (同じ名前があれば、調べた後にできたものでも失敗する。リンクはたどらない)。
// accept があれば、作ったファイルを見て false なら消してやめる
inline bool writeWav(const std::filesystem::path& path, const Wav& w, std::string& err, const std::function<bool(HANDLE)>& accept = {}) {
    std::string b;
    const auto put = [&](uint32_t v, int n) { b.append(reinterpret_cast<const char*>(&v), static_cast<size_t>(n)); };
    const uint32_t nch = static_cast<uint32_t>(w.ch.size());
    const size_t frames = w.ch.empty() ? 0 : w.ch[0].size();
    const uint64_t bytes = static_cast<uint64_t>(frames) * nch * 4;
    if (bytes > 0xFFFFFF00ull) {
        err = "The result is too long for a WAV file";
        return false;
    }
    b += "RIFF";
    put(static_cast<uint32_t>(bytes) + 36, 4);
    b += "WAVEfmt ";
    put(16, 4);
    put(3, 2);
    put(nch, 2);
    put(static_cast<uint32_t>(w.sampleRate), 4);
    put(static_cast<uint32_t>(w.sampleRate) * nch * 4, 4);
    put(nch * 4, 2);
    put(32, 2);
    b += "data";
    put(static_cast<uint32_t>(bytes), 4);
    for (size_t i = 0; i < frames; ++i) {
        for (const auto& c : w.ch) b.append(reinterpret_cast<const char*>(&c[i]), 4);
    }
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = GetLastError() == ERROR_FILE_EXISTS ? "The output file already exists" : "Could not write the WAV file";
        return false;
    }
    DWORD wrote = 0;
    bool ok = !accept || accept(h);
    if (!ok) err = "The output file is not in an allowed folder";
    else if (!(ok = WriteFile(h, b.data(), static_cast<DWORD>(b.size()), &wrote, nullptr) && wrote == b.size()))
        err = "Could not write the WAV file";
    if (!ok) {
        FILE_DISPOSITION_INFO gone{TRUE};
        SetFileInformationByHandle(h, FileDispositionInfo, &gone, sizeof(gone));
    }
    CloseHandle(h);
    return ok;
}

}  // namespace scope
