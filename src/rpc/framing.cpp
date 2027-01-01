#include "rpc/framing.h"

#include <charconv>

namespace rpc {

namespace {

constexpr size_t kMaxHeader = 8 * 1024;
constexpr std::string_view kEnd = "\r\n\r\n";

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

bool equalsIgnoreCase(std::string_view a, std::string_view lower) {
    if (a.size() != lower.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const char c = a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] + ('a' - 'A')) : a[i];
        if (c != lower[i]) return false;
    }
    return true;
}

// ヘッダ全体から本文の長さを読む。無い・数字でない・大きすぎるなら false
bool parseLength(std::string_view header, size_t& length, bool& tooLarge) {
    bool found = false;
    while (!header.empty()) {
        const size_t eol = header.find("\r\n");
        const std::string_view line = header.substr(0, eol);
        header.remove_prefix(eol == std::string_view::npos ? header.size() : eol + 2);
        const size_t colon = line.find(':');
        if (colon == std::string_view::npos || !equalsIgnoreCase(trim(line.substr(0, colon)), "content-length")) continue;
        const std::string_view text = trim(line.substr(colon + 1));
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), length);
        const bool number = end == text.data() + text.size() && !text.empty();
        if (number && (error == std::errc::result_out_of_range || (error == std::errc{} && length > FrameDecoder::kMaxBody))) {
            tooLarge = true;
            return false;
        }
        if (error != std::errc{} || !number) return false;
        found = true;
    }
    return found;
}

}  // namespace

std::string encodeFrame(std::string_view body) {
    std::string out = "Content-Length: " + std::to_string(body.size());
    out.reserve(out.size() + kEnd.size() + body.size());
    out += kEnd;
    out += body;
    return out;
}

std::vector<std::string> FrameDecoder::feed(std::string_view bytes) {
    std::vector<std::string> out;
    if (broken_) return out;
    buffer_ += bytes;
    size_t pos = 0;  // 読み終えた所。まとめて届いたときに何度も詰め直さないよう、最後に 1 回だけ消す
    for (;;) {
        if (!haveHeader_) {
            const size_t end = std::string_view(buffer_).substr(pos, kMaxHeader + kEnd.size()).find(kEnd);
            if (end == std::string_view::npos) {
                broken_ = buffer_.size() - pos > kMaxHeader + kEnd.size();
                break;
            }
            if (!parseLength(std::string_view(buffer_).substr(pos, end), need_, tooLarge_)) {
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

}  // namespace rpc
