// JDK を探す。順は JAVA_HOME、PATH の java.exe、よく使われるインストール先 (新しい版から)。存在しない場所を指す JAVA_HOME は飛ばす
#pragma once
#include <windows.h>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace java {

namespace fs = std::filesystem;

struct Jdk {
    fs::path home;    // bin\java.exe のあるフォルダーの親
    int version = 0;  // 21 など。分からなければ 0
};

inline std::wstring env(const wchar_t* name) {
    const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (!n) return {};
    std::wstring v(n, L'\0');
    v.resize(GetEnvironmentVariableW(name, v.data(), n));
    return v;
}

// JDK の release ファイルの中身から版を読む: JAVA_VERSION="21.0.12" → 21、"1.8.0_402" → 8
inline int parseRelease(const std::string& text) {
    constexpr std::string_view kKey = "JAVA_VERSION=\"";
    const size_t at = text.find(kKey);
    if (at == std::string::npos) return 0;
    const char* p = text.data() + at + kKey.size();
    const char* end = text.data() + text.size();
    int major = 0;
    const auto r = std::from_chars(p, end, major);
    if (major == 1 && r.ptr < end && *r.ptr == '.') std::from_chars(r.ptr + 1, end, major);
    return major;
}

inline Jdk inspect(const fs::path& home) {
    std::error_code ec;
    if (home.empty() || !fs::is_regular_file(home / L"bin" / L"java.exe", ec)) return {};
    std::ifstream f(home / L"release", std::ios::binary);
    return {home, parseRelease({std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()})};
}

inline std::vector<Jdk> candidates() {
    std::vector<Jdk> out;
    const auto add = [&out](const Jdk& j) {
        if (!j.home.empty()) out.push_back(j);
    };
    add(inspect(env(L"JAVA_HOME")));
    wchar_t buf[MAX_PATH * 4];
    if (const DWORD n = SearchPathW(env(L"PATH").c_str(), L"java.exe", nullptr, static_cast<DWORD>(std::size(buf)), buf, nullptr); n && n < std::size(buf))
        add(inspect(fs::path(buf).parent_path().parent_path()));  // 中継だけの java.exe (Oracle の javapath) なら bin の形にならず、飛ばされる

    std::vector<Jdk> installed;
    const std::pair<const wchar_t*, std::vector<const wchar_t*>> roots[] = {
        {L"ProgramFiles", {L"Eclipse Adoptium", L"Java", L"Microsoft", L"Zulu", L"Amazon Corretto", L"BellSoft"}},
        {L"LOCALAPPDATA", {L"Programs\\Eclipse Adoptium", L"Programs\\Microsoft"}},
        {L"USERPROFILE", {L".jdks"}},
    };
    for (const auto& [base, names] : roots) {
        const std::wstring b = env(base);
        if (b.empty()) continue;
        for (const wchar_t* name : names) {
            std::error_code ec;
            for (fs::directory_iterator it(fs::path(b) / name, ec), end; !ec && it != end; it.increment(ec))
                if (Jdk j = inspect(it->path()); !j.home.empty()) installed.push_back(std::move(j));
        }
    }
    std::ranges::stable_sort(installed, std::greater{}, &Jdk::version);
    for (const auto& j : installed) add(j);
    return out;
}

// atLeast 以上の最初の JDK。なければ home が空
inline Jdk find(int atLeast = 0) {
    for (const auto& j : candidates())
        if (j.version >= atLeast) return j;
    return {};
}

}  // namespace java
