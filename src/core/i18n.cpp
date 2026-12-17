#include "core/i18n.h"

#include <windows.h>

#include <atomic>
#include <exception>
#include <unordered_map>

#include "core/files.h"
#include "core/json.h"
#include "core/text.h"

namespace core {

namespace {

std::atomic<Lang> g_lang{Lang::Ja};

const std::unordered_map<std::string_view, const char*>& enTable() {
    static const std::unordered_map<std::string_view, const char*> table = {
#include "core/i18n_en.inc"
    };
    return table;
}

std::string envLanguage() {
    const DWORD n = GetEnvironmentVariableW(L"CPP_EDITOR_LANG", nullptr, 0);
    if (n <= 1) return {};
    std::wstring buf(n, L'\0');
    const DWORD got = GetEnvironmentVariableW(L"CPP_EDITOR_LANG", buf.data(), n);
    buf.resize(got);
    return toUtf8(buf);
}

}  // namespace

void setLanguage(Lang lang) { g_lang.store(lang, std::memory_order_relaxed); }

Lang language() { return g_lang.load(std::memory_order_relaxed); }

std::optional<Lang> parseLanguage(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n'))
        text.remove_suffix(1);
    if (text.size() != 2) return std::nullopt;
    const char a = text[0] >= 'A' && text[0] <= 'Z' ? static_cast<char>(text[0] - 'A' + 'a') : text[0];
    const char b = text[1] >= 'A' && text[1] <= 'Z' ? static_cast<char>(text[1] - 'A' + 'a') : text[1];
    if (a == 'j' && b == 'a') return Lang::Ja;
    if (a == 'e' && b == 'n') return Lang::En;
    return std::nullopt;
}

const char* languageCode(Lang lang) { return lang == Lang::En ? "en" : "ja"; }

Lang detectLanguage(std::string_view stateLang) {
    if (const auto env = parseLanguage(envLanguage())) return *env;
    if (const auto saved = parseLanguage(stateLang)) return *saved;
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_JAPANESE ? Lang::Ja : Lang::En;
}

Lang detectLanguageFromDataDir() {
    std::string saved;
    try {
        if (const auto bytes = readFile(dataDir() / L"state.json")) {
            const json::Value v = json::parse(*bytes);
            if (v.isObject()) saved = v["language"].str();
        }
    } catch (const std::exception&) {
    }
    return detectLanguage(saved);
}

const char* tr(const char* ja) {
    if (!ja || language() == Lang::Ja) return ja;
    const auto& table = enTable();
    const auto it = table.find(std::string_view(ja));
    return it == table.end() ? ja : it->second;
}

}  // namespace core
