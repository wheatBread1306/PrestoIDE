#include "app/search_core.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <regex>
#include <thread>

#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"
#include "editor/file_text.h"

namespace app {

namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxFileBytes = 5 * 1024 * 1024, kMaxRegexLine = 2000, kMaxLineText = 500, kMaxMatches = 5000;

// 単語の境目は ASCII の英数字と _ だけで見る。「areaを計算」の area も単語として見つかる
bool isWord(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }
bool isContinuation(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

std::string lowerAscii(std::string_view s) {
    std::string r(s);
    for (char& c : r)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return r;
}

bool wholeWord(std::string_view line, size_t at, size_t length) {
    const size_t end = at + length;
    const bool startOk = at == 0 || !isWord(line[at]) || !isWord(line[at - 1]);
    const bool endOk = end >= line.size() || !isWord(line[end - 1]) || !isWord(line[end]);
    return startOk && endOk;
}

std::string clipped(std::string_view line) {
    size_t n = std::min(line.size(), kMaxLineText);
    while (n > 0 && n < line.size() && isContinuation(line[n])) --n;
    return std::string(line.substr(0, n));
}

size_t utf8Length(std::wstring_view w) {
    size_t n = 0;
    for (const wchar_t c : w) n += c < 0x80 ? 1u : c < 0x800 ? 2u : (c >= 0xD800 && c < 0xE000) ? 2u : 3u;  // サロゲートは 2 つで 4 バイト
    return n;
}

// 式の用意は 1 回だけ。複数のファイルに同じものを使う
class Searcher {
public:
    Searcher(const Query& q, std::string* error) : query_(q), needle_(q.matchCase ? q.text : lowerAscii(q.text)) {
        if (!q.regex || q.text.empty()) return;
        try {
            auto flags = std::regex::ECMAScript | std::regex::optimize;
            if (!q.matchCase) flags |= std::regex::icase;
            regex_.assign(core::toWide(q.text), flags);  // 日本語も 1 文字として扱えるように、UTF-16 で探す
        } catch (const std::regex_error&) {
            valid_ = false;
            if (error) *error = core::tr("正規表現が正しくありません");
        }
    }
    bool valid() const { return valid_ && !query_.text.empty(); }

    std::vector<Match> run(std::string_view text, size_t limit, const std::atomic<bool>* cancel, std::string* error) const {
        std::vector<Match> found;
        if (!valid()) return found;
        const bool fold = !query_.regex && !query_.matchCase;
        const std::string folded = fold ? lowerAscii(text) : std::string();
        const std::string_view hay = fold ? std::string_view(folded) : text;
        int lineNumber = 0;
        for (size_t start = 0; start <= text.size() && found.size() < limit; ++lineNumber) {
            if (cancel && *cancel) break;
            size_t next = text.find('\n', start);
            if (!query_.regex) {  // 一致のある行まで一度に進む
                const size_t hit = hay.find(needle_, start);
                if (hit == std::string_view::npos) break;
                while (next != std::string_view::npos && next < hit) {
                    start = next + 1;
                    ++lineNumber;
                    next = text.find('\n', start);
                }
            }
            size_t end = std::min(next, text.size());
            if (next != std::string_view::npos && end > start && text[end - 1] == '\r') --end;
            const std::string_view line = text.substr(start, end - start);
            const auto add = [&](size_t at, size_t length) {
                if (found.size() < limit && length > 0 && (!query_.wholeWord || wholeWord(line, at, length)))
                    found.push_back({lineNumber, static_cast<int>(at), static_cast<int>(length), clipped(line)});
            };
            if (query_.regex) {
                if (!regexLine(line, add, error)) break;
            } else {
                const std::string_view hayLine = hay.substr(start, end - start);
                for (size_t at = hayLine.find(needle_); at != std::string_view::npos && found.size() < limit;) {
                    const size_t before = found.size();
                    add(at, needle_.size());
                    at = hayLine.find(needle_, at + (found.size() > before ? needle_.size() : 1));
                }
            }
            if (next == std::string_view::npos) break;
            start = next + 1;
        }
        return found;
    }

private:
    template <class Add>
    bool regexLine(std::string_view line, const Add& add, std::string* error) const {
        if (line.size() > kMaxRegexLine) return true;
        const std::wstring w = core::toWide(line);
        try {
            size_t counted = 0, bytes = 0;  // UTF-16 の位置をバイトの位置に直す
            for (std::wsregex_iterator i(w.begin(), w.end(), regex_), last; i != last; ++i) {
                const auto at = static_cast<size_t>(i->position()), length = static_cast<size_t>(i->length());
                bytes += utf8Length(std::wstring_view(w).substr(counted, at - counted));
                counted = at;
                add(bytes, utf8Length(std::wstring_view(w).substr(at, length)));
            }
        } catch (const std::regex_error&) {  // 組み合わせが多すぎる。続けても同じなので、全体をやめる
            if (error) *error = core::tr("正規表現が複雑すぎます");
            return false;
        }
        return true;
    }

    Query query_;
    std::string needle_;
    std::wregex regex_;
    bool valid_ = true;
};

}  // namespace

std::vector<Match> searchText(std::string_view utf8, const Query& q, size_t limit, std::string* error) {
    return Searcher(q, error).run(utf8, limit, nullptr, error);
}

struct SearchJob::Impl {
    std::vector<fs::path> files;
    std::map<std::wstring, std::string> overrides;
    Query query;
    core::Post post;
    // post 済みの仕事と共有する。alive は持ち主のスレッドだけが触る
    struct Shared {
        bool alive = true;
        std::function<void(std::vector<FileMatches>)> onPart;
        std::function<void(bool, std::string)> onDone;
    };
    std::shared_ptr<Shared> shared = std::make_shared<Shared>();
    std::atomic<bool> cancel = false;
    std::thread thread;

    std::vector<Match> searchFile(const Searcher& searcher, const fs::path& file, size_t limit, std::string& error) const {
        if (const auto it = overrides.find(core::pathKey(file)); it != overrides.end()) return searcher.run(it->second, limit, &cancel, &error);
        std::error_code ec;
        const auto size = fs::file_size(file, ec);
        if (ec || size > kMaxFileBytes) return {};
        const auto bytes = core::readFile(file);
        if (!bytes) return {};
        const auto text = editor::decodeFile(*bytes);
        return text ? searcher.run(text->text, limit, &cancel, &error) : std::vector<Match>();
    }

    void run() {
        using Clock = std::chrono::steady_clock;
        std::string error;
        const Searcher searcher(query, &error);
        std::vector<FileMatches> part;
        size_t total = 0;
        bool truncated = false;
        auto sent = Clock::now();
        const auto flush = [&] {
            sent = Clock::now();
            if (part.empty()) return;
            post([s = shared, list = std::make_shared<std::vector<FileMatches>>(std::move(part))] {
                if (!s->alive) return;
                const auto f = s->onPart;  // 中でこの検索が破棄されてもよいように写す
                f(std::move(*list));
            });
            part.clear();
        };
        for (size_t i = 0; searcher.valid() && error.empty() && i < files.size() && !cancel; ++i) {
            try {
                auto matches = searchFile(searcher, files[i], kMaxMatches + 1 - total, error);  // 1 件多く探して、続きがあるかを知る
                if (matches.size() > kMaxMatches - total) {
                    matches.resize(kMaxMatches - total);
                    truncated = true;
                }
                total += matches.size();
                if (!matches.empty()) part.push_back({files[i], std::move(matches)});
            } catch (const std::exception&) {
                // 読めないファイルは飛ばす
            }
            if (truncated) break;
            if (Clock::now() - sent >= std::chrono::milliseconds(100)) flush();
        }
        if (cancel) return;
        flush();
        post([s = shared, truncated, error] {
            if (!s->alive) return;
            const auto f = s->onDone;
            f(truncated, error);
        });
    }
};

SearchJob::SearchJob(std::vector<fs::path> files, std::vector<Override> overrides, Query q, core::Post post,
                     std::function<void(std::vector<FileMatches>)> onPart, std::function<void(bool, std::string)> onDone)
    : impl_(std::make_unique<Impl>()) {
    impl_->files = std::move(files);
    for (auto& [file, text] : overrides) impl_->overrides[core::pathKey(file)] = std::move(text);
    impl_->query = std::move(q);
    impl_->post = std::move(post);
    impl_->shared->onPart = std::move(onPart);
    impl_->shared->onDone = std::move(onDone);
    impl_->thread = std::thread([i = impl_.get()] {
        try {
            i->run();
        } catch (const std::exception& e) {
            OutputDebugStringA(e.what());
        }
    });
}

SearchJob::~SearchJob() {
    impl_->shared->alive = false;
    impl_->cancel = true;
    impl_->thread.join();
}

}  // namespace app
