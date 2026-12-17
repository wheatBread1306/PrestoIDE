#include "dap/wire.h"

#include <algorithm>
#include <charconv>
#include <format>

#include "core/i18n.h"
#include "core/text.h"

namespace dap::wire {

namespace {

std::filesystem::path sourcePath(const json::Value& source) {
    const std::string p = source["path"].str();
    return p.empty() ? std::filesystem::path() : core::pathFromUtf8(p);
}

// 続いた空白を 1 つにし、両端を削る
std::string squeeze(std::string_view s) {
    std::string out;
    for (const char c : s) {
        if (c != ' ' && c != '\t') out += c;
        else if (!out.empty() && out.back() != ' ') out += ' ';
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// eflags だけは 2 進で届く
std::string binaryToHex(const std::string& value) {
    if (!value.starts_with("0b")) return value;
    uint64_t n = 0;
    const char* end = value.data() + value.size();
    const auto r = std::from_chars(value.data() + 2, end, n, 2);
    return r.ec == std::errc() && r.ptr == end ? std::format("0x{:08X}", n) : value;
}

}  // namespace

uint64_t parseAddress(std::string_view text) {
    if (text.starts_with("0x") || text.starts_with("0X")) text.remove_prefix(2);
    uint64_t n = 0;
    const auto r = std::from_chars(text.data(), text.data() + text.size(), n, 16);
    return r.ec == std::errc() ? n : 0;
}

std::string formatAddress(uint64_t address) { return std::format("0x{:X}", address); }

int toExitCode(double number) {
    if (!(number >= -9.0e15 && number <= 9.0e15)) return -1;
    return static_cast<int>(static_cast<uint32_t>(static_cast<int64_t>(number)));
}

size_t incompleteTail(std::string_view bytes) {
    const size_t limit = std::min<size_t>(3, bytes.size());
    for (size_t n = 1; n <= limit; ++n) {
        const auto c = static_cast<unsigned char>(bytes[bytes.size() - n]);
        if (c >= 0x80 && c < 0xC0) continue;  // 続きのバイト
        const size_t need = c >= 0xF0 && c < 0xF8 ? 4 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xC2 && c < 0xE0 ? 2 : 1;
        return need > n ? n : 0;
    }
    return 0;
}

std::optional<ExceptionInfo> parseException(std::string_view description) {
    constexpr std::string_view head = "Exception 0x";
    if (!description.starts_with(head)) return std::nullopt;
    ExceptionInfo e;
    const char* begin = description.data() + head.size();
    if (std::from_chars(begin, description.data() + description.size(), e.code, 16).ec != std::errc()) return std::nullopt;
    const std::string code = std::format("0x{:08X}", e.code);
    e.text = description;
    if (e.code == 0xE06D7363) e.text = core::trf("C++ の例外が捕まえられませんでした ({})", code);
    if (e.code == 0xC0000005) {
        constexpr std::string_view kWrite = "violation writing location ";
        constexpr std::string_view kRead = "violation reading location ";
        if (const size_t writeAt = description.find(kWrite); writeAt != std::string_view::npos) {
            e.text = core::trf("アクセス違反: {} への書き込み ({})", description.substr(writeAt + kWrite.size()), code);
        } else if (const size_t readAt = description.find(kRead); readAt != std::string_view::npos) {
            e.text = core::trf("アクセス違反: {} からの読み取り ({})", description.substr(readAt + kRead.size()), code);
        }
    }
    return e;
}

std::vector<Thread> threads(const json::Value& body) {
    std::vector<Thread> out;
    for (const auto& t : body["threads"].array) {
        // 実行中は id 0 だけが返る。番号として使えないが、呼び出し側が「応答あり」と分かるように残す
        out.push_back({t["id"].integer(), t["name"].str()});
    }
    return out;
}

std::vector<Frame> frames(const json::Value& body) {
    std::vector<Frame> out;
    for (const auto& f : body["stackFrames"].array) {
        Frame x;
        x.id = f["id"].integer();
        x.name = f["name"].str();
        x.file = sourcePath(f["source"]);
        if (!x.file.empty()) x.line = f["line"].integer();  // ソースが無いときの line は逆アセンブルの行
        x.address = parseAddress(f["instructionPointerReference"].str());
        out.push_back(std::move(x));
    }
    return out;
}

std::vector<Scope> scopes(const json::Value& body) {
    std::vector<Scope> out;
    for (const auto& s : body["scopes"].array) {
        Scope x{s["name"].str(), s["variablesReference"].integer(), s["expensive"].truthy()};
        if (x.name == "Local") x.name = "Locals";
        if (x.name == "Static" || x.name == "Global") {
            x.name += 's';
            x.expensive = true;  // CRT の変数ばかりで多い
        }
        out.push_back(std::move(x));
    }
    return out;
}

std::vector<Variable> variables(const json::Value& body) {
    std::vector<Variable> out;
    for (const auto& v : body["variables"].array) {
        Variable x{v["name"].str(), v["value"].str(), v["type"].str(), v["variablesReference"].integer()};
        if (x.name == "eflags" || x.name == "rflags") x.value = binaryToHex(x.value);
        out.push_back(std::move(x));
    }
    return out;
}

std::vector<Instruction> instructions(const json::Value& body) {
    const auto& list = body["instructions"].array;
    std::vector<Instruction> out;
    out.reserve(list.size());
    for (const auto& i : list) {
        Instruction x;
        x.address = parseAddress(i["address"].str());
        x.bytes = squeeze(i["instructionBytes"].str());
        x.text = squeeze(i["instruction"].str());
        x.line = i["line"].integer();
        x.function = i["symbol"].str();
        out.push_back(std::move(x));
    }
    // location は行が変わった所にだけ付くので、直前のものを引き継ぐ
    size_t first = 0;
    while (first < list.size() && !list[first]["location"].isObject()) ++first;
    std::filesystem::path current;
    for (size_t i = first; i < out.size(); ++i) {
        if (list[i]["location"].isObject()) current = sourcePath(list[i]["location"]);
        if (current.empty()) out[i].line = 0;
        if (out[i].line > 0) out[i].file = current;
    }
    // 先頭は前の location を見ていない。同じ関数なら、後ろの最初のものと同じファイルとみなす
    for (size_t i = 0; i < first; ++i) {
        if (first < out.size() && out[i].function == out[first].function && !out[first].file.empty()) {
            if (out[i].line > 0) out[i].file = out[first].file;
        } else {
            out[i].line = 0;
        }
    }
    return out;
}

bool isUserSource(const std::filesystem::path& file) {
    if (file.empty()) return false;
    const std::wstring key = core::pathKey(file);
    for (const wchar_t* part : {L"\\VC\\Tools\\MSVC\\", L"\\Windows Kits\\"})
        if (key.find(core::pathKey(part)) != std::wstring::npos || file.wstring().find(part) != std::wstring::npos) return false;
    std::error_code ec;
    return std::filesystem::exists(file, ec);
}

}  // namespace dap::wire
