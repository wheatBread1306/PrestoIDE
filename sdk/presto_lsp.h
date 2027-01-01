// PrestoIDE プラグイン SDK: "Content-Length: N\r\n\r\n<本文>" の区切り (LSP と DAP)
#pragma once
#include <charconv>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace presto {

inline std::string encodeFrame(std::string_view body) {
    std::string out = "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
    out += body;
    return out;
}

// 届いたバイト列を渡すと、完成した本文だけを順に返す。どこで切れて届いてもよい。
// ヘッダ名の大文字小文字は区別しない。長さが無い・数字でない・maxBody を超える、またはヘッダが 8 KB を超えたら
// broken() になり、以後は何も返さない
class FrameDecoder {
public:
    explicit FrameDecoder(size_t maxBody = 256u * 1024 * 1024) : maxBody_(maxBody) {}
    std::vector<std::string> feed(std::string_view bytes) {
        constexpr size_t kMaxHeader = 8 * 1024;
        constexpr std::string_view kEnd = "\r\n\r\n";
        std::vector<std::string> out;
        if (broken_) return out;
        buffer_ += bytes;
        size_t pos = 0;  // 読み終えた所。最後に 1 回だけ消す
        for (;;) {
            if (!haveHeader_) {
                const size_t end = std::string_view(buffer_).substr(pos, kMaxHeader + kEnd.size()).find(kEnd);
                if (end == std::string_view::npos) {
                    broken_ = buffer_.size() - pos > kMaxHeader + kEnd.size();
                    break;
                }
                if (!parseLength(std::string_view(buffer_).substr(pos, end), need_)) {
                    broken_ = true;
                    break;
                }
                pos += end + kEnd.size();
                haveHeader_ = true;
            }
            if (buffer_.size() - pos < need_) break;
            out.push_back(buffer_.substr(pos, need_));
            pos += need_;
            haveHeader_ = false;
        }
        if (broken_)
            std::string().swap(buffer_);
        else
            buffer_.erase(0, pos);
        return out;
    }
    bool broken() const { return broken_; }

private:
    static std::string_view trim(std::string_view s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
        return s;
    }
    static bool isContentLength(std::string_view name) {
        constexpr std::string_view kName = "content-length";
        if (name.size() != kName.size()) return false;
        for (size_t i = 0; i < name.size(); ++i) {
            const char c = name[i] >= 'A' && name[i] <= 'Z' ? static_cast<char>(name[i] + ('a' - 'A')) : name[i];
            if (c != kName[i]) return false;
        }
        return true;
    }
    bool parseLength(std::string_view header, size_t& length) const {
        bool found = false;
        while (!header.empty()) {
            const size_t eol = header.find("\r\n");
            const std::string_view line = header.substr(0, eol);
            header.remove_prefix(eol == std::string_view::npos ? header.size() : eol + 2);
            const size_t colon = line.find(':');
            if (colon == std::string_view::npos || !isContentLength(trim(line.substr(0, colon)))) continue;
            const std::string_view text = trim(line.substr(colon + 1));
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), length);
            if (error != std::errc{} || end != text.data() + text.size() || length > maxBody_) return false;
            found = true;
        }
        return found;
    }

    size_t maxBody_;
    std::string buffer_;
    size_t need_ = 0;  // 本文の長さ (haveHeader_ のとき)
    bool haveHeader_ = false;
    bool broken_ = false;
};

}  // namespace presto
