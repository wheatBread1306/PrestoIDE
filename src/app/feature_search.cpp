// U6: 全文検索、参照、リネーム、整形
#include <algorithm>
#include <map>
#include <optional>
#include <tuple>

#include "app/code_timer.h"
#include "app/features.h"
#include "app/lang_service.h"
#include "app/search_panel.h"
#include "app/search_rename.h"
#include "core/files.h"
#include "core/i18n.h"
#include "core/text.h"
#include "editor/worker.h"

namespace app {

namespace fs = std::filesystem;
namespace theme = ui::theme;

namespace {

constexpr UINT kTypeDelay = 200, kFilesRetry = 200, kIndexPoll = 300;
constexpr int kMaxMatches = 5000;

std::string fileName(const fs::path& p) { return core::toUtf8(p.filename().wstring()); }

bool before(const lsp::Location& a, const lsp::Location& b) {
    const auto x = core::pathKey(a.file), y = core::pathKey(b.file);
    return std::tie(x, a.range.start.line, a.range.start.col) < std::tie(y, b.range.start.line, b.range.start.col);
}

std::optional<std::string> readText(const fs::path& file) {
    const auto bytes = core::readFile(file);
    if (!bytes) return std::nullopt;
    auto text = editor::decodeFile(*bytes);
    return text ? std::optional(std::move(text->text)) : std::nullopt;
}

class SearchFeature final : public Feature {
public:
    explicit SearchFeature(Shell& shell)
        : shell_(shell), panel_(shell), searchTimer_([this] { search(); }), indexTimer_([this] { pollIndex(); }), referenceTimer_([this] { pollReferences(); }) {
        panel_.queryChanged.connect([this] {
            stopSearch();
            panel_.setTitle(panel_.query().text.empty() ? "" : core::tr("検索中…"), !panel_.query().text.empty());
            searchTimer_.start(kTypeDelay);
        });
        addCommands();
        shell_.addTestState("search", [this] { return panel_.testState(filesReady()); });
    }

private:
    // 名前の変更 1 回分
    struct Rename {
        fs::path file;
        lsp::Pos pos;
        std::string from, to;
    };
    struct References {
        fs::path file;
        lsp::Pos pos;
        std::string name;
    };
    struct Versions {  // 頼んだときの、開いている文書の版
        std::map<std::wstring, int> list;
    };

    void addCommands();
    bool filesReady() const { return shell_.files() && !shell_.files()->files().empty(); }

    // 検索
    void openSearch();
    void search();
    void stopSearch() {
        searchTimer_.stop();
        referenceTimer_.stop();
        job_.reset();
        ++references_;
    }

    // clangd に頼むもの
    editor::Document* readyDocument(const char* id);  // 頼めなければ理由を出して nullptr
    void findReferences();
    void requestReferences(const References& q);
    void showReferences(const References& q, std::vector<lsp::Location> places);
    void pollReferences();
    void format();

    void rename();
    void pollIndex();
    void requestRename(const Rename& r);
    void received(const Rename& r, const Versions& versions, std::vector<lsp::FileEdit> edits);
    void applyRename(const Rename& r, const std::vector<lsp::FileEdit>& edits);
    void undoRename();
    void finishUndo(const std::vector<std::optional<std::string>>& disk);

    Versions versions() const {
        Versions v;
        for (const auto* d : shell_.editor().documents()) v.list[core::pathKey(d->path())] = d->version();
        return v;
    }
    bool unchanged(const Versions& v, const std::vector<lsp::FileEdit>& edits) const;
    // 開いていないファイルの中身を裏で読み、edits と同じ並びで返す (開いているものと読めないものは nullopt)
    void readClosed(const std::vector<lsp::FileEdit>& edits, std::function<void(std::vector<std::optional<std::string>>)> done);

    void status(const std::string& text) { shell_.setStatus(StatusSlot::Project, text); }
    void notice(const char* id, const std::string& text, ui::Color color = theme::error) {
        shell_.editor().showNotice({id, text, color, {}, nullptr});
    }
    void renameFailed(const std::string& why) {
        status("");
        notice("rename", core::trf("名前を変えられません: {}", why));
    }

    Shell& shell_;
    SearchPanel panel_;
    Timer searchTimer_, indexTimer_, referenceTimer_;
    std::unique_ptr<SearchJob> job_;
    int references_ = 0, renames_ = 0, formats_ = 0;  // 新しい操作をしたら、前の応答は捨てる
    std::optional<Rename> waiting_;                   // 索引ができるのを待っている
    References asked_;                                // 出している参照。索引ができたら調べ直す
    int readyPolls_ = 0, referencePolls_ = 0;
    struct Done {
        Rename what;
        std::vector<lsp::FileEdit> edits;  // 当てたもの
    };
    std::optional<Done> undo_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);  // UI スレッドだけが見る
    editor::Worker worker_;                                       // 最初に止まるよう、最後に置く
};

void SearchFeature::addCommands() {
    const auto add = [this](const char* id, const char* title, std::vector<std::string> keys, Group group, std::function<void()> run,
                            std::function<bool()> enabled = nullptr, bool inTerminal = false) {
        Command c;
        c.id = id;
        c.title = title;
        c.keys = std::move(keys);
        c.run = std::move(run);
        c.enabled = std::move(enabled);
        c.inTerminal = inTerminal;
        c.group = group;
        shell_.commands().add(std::move(c));
    };
    const auto hasRoot = [this] { return !shell_.root().empty(); };
    const auto hasDocument = [this] { return shell_.editor().active() != nullptr; };
    const auto inPanel = [this] { return panel_.hasFocus(); };
    add("search.files", core::tr("フォルダーを指定して検索"), {"Ctrl+Shift+F"}, Group::Edit, [this] { openSearch(); }, hasRoot, true);
    add("panel.search", core::tr("検索"), {"Alt+3"}, Group::View, [this] { panel_.toggle(); }, hasRoot, true);
    add("search.case", core::tr("検索: 大文字と小文字を区別する"), {"Alt+C"}, Group::Edit, [this] { panel_.flip(&Query::matchCase); }, inPanel);
    add("search.word", core::tr("検索: 単語単位で検索する"), {"Alt+W"}, Group::Edit, [this] { panel_.flip(&Query::wholeWord); }, inPanel);
    add("search.regex", core::tr("検索: 正規表現を使用する"), {"Alt+X"}, Group::Edit, [this] { panel_.flip(&Query::regex); }, inPanel);
    add("search.references", core::tr("参照へ移動"), {"Alt+F7"}, Group::Code, [this] { findReferences(); }, hasDocument);
    add("code.rename", core::tr("シンボルの名前変更"), {"Shift+F6"}, Group::Code, [this] { rename(); }, hasDocument);
    add("code.undoRename", core::tr("名前の変更を元に戻す"), {}, Group::Code, [this] { undoRename(); }, [this] { return undo_.has_value(); });
    add("code.format", core::tr("ドキュメントのフォーマット"), {"Ctrl+Alt+L"}, Group::Code, [this] { format(); }, hasDocument);
}

// ---- 全文検索 ----

void SearchFeature::openSearch() {
    const lsp::Range s = shell_.editor().selection();
    const auto* d = shell_.editor().active();
    std::string text = panel_.query().text;
    if (d && !panel_.hasFocus() && s.start.line == s.end.line && s.start.col != s.end.col) {
        const int from = std::min(s.start.col, s.end.col), to = std::max(s.start.col, s.end.col);
        const std::string line = d->lineText(s.start.line);
        if (to - from < 1000 && static_cast<size_t>(to) <= line.size()) text = line.substr(static_cast<size_t>(from), static_cast<size_t>(to - from));
    }
    panel_.setQueryText(text);
    panel_.reveal(false);
    search();
}

void SearchFeature::search() {
    stopSearch();
    const Query q = panel_.query();
    if (q.text.empty()) {
        panel_.clear();
        return panel_.setTitle("", false);
    }
    if (!filesReady()) {  // 起動した直後
        panel_.clear();
        panel_.setTitle(core::tr("ファイルの一覧を作っています…"), true);
        return searchTimer_.start(kFilesRetry);
    }
    std::vector<fs::path> files;
    files.reserve(shell_.files()->files().size());
    for (const auto& f : shell_.files()->files()) files.push_back(shell_.root() / f);
    std::vector<SearchJob::Override> overrides;
    for (const auto* d : shell_.editor().documents())
        if (d->dirty()) overrides.emplace_back(d->path(), d->text());
    panel_.clear();
    panel_.setTitle(core::tr("検索中…"), true);
    job_ = std::make_unique<SearchJob>(
        std::move(files), std::move(overrides), q, shell_.post(),
        [this](std::vector<FileMatches> part) {
            panel_.append(std::move(part));
            panel_.setTitle(core::trf("検索中… ({})", panel_.matches()), true);
        },
        [this, text = q.text](bool truncated, const std::string& error) {
            if (!error.empty()) return panel_.setTitle(error, false, true);
            panel_.setTitle(truncated ? core::trf("検索: {} ({} 件で打ち切り)", text, kMaxMatches)
                                      : core::trf("検索: {} ({})", text, panel_.matches()),
                            false);
        });
}

// ---- clangd に頼む前の確認 ----

editor::Document* SearchFeature::readyDocument(const char* id) {
    auto* d = shell_.editor().active();
    if (!d) return nullptr;
    shell_.editor().clearNotice(id);
    if (shell_.lang && shell_.lang->clientFor(d)) return d;
    const bool cpp = editor::isCppFile(d->path());
    notice(id,
           cpp ? core::tr("clangd が動いていないので使えません。少し待ってから、もう一度試してください")
               : core::tr("この種類のファイルには言語サーバーがありません"),
           theme::warning);
    return nullptr;
}

bool SearchFeature::unchanged(const Versions& v, const std::vector<lsp::FileEdit>& edits) const {
    return std::ranges::all_of(edits, [&](const lsp::FileEdit& f) {
        const auto* d = shell_.editor().find(f.file);
        const auto it = v.list.find(core::pathKey(f.file));
        return !d || it == v.list.end() || it->second == d->version();  // 後から開いたものは、この後の中身の確認で見る
    });
}

void SearchFeature::readClosed(const std::vector<lsp::FileEdit>& edits, std::function<void(std::vector<std::optional<std::string>>)> done) {
    std::vector<fs::path> files;
    for (const auto& f : edits) files.push_back(shell_.editor().find(f.file) ? fs::path() : f.file);
    worker_.add([files, done, post = shell_.post(), alive = std::weak_ptr<bool>(alive_)] {
        auto texts = std::make_shared<std::vector<std::optional<std::string>>>();
        for (const auto& f : files) texts->push_back(f.empty() ? std::nullopt : readText(f));
        post([texts, done, alive] {
            if (alive.lock()) done(std::move(*texts));
        });
    });
}

// ---- 参照 ----

void SearchFeature::findReferences() {
    auto* d = readyDocument("references");
    if (!d) return;
    const lsp::Pos pos = shell_.editor().caret();
    const lsp::Range word = shell_.editor().wordAt(pos);
    const std::string name = d->lineText(word.start.line).substr(static_cast<size_t>(word.start.col), static_cast<size_t>(word.end.col - word.start.col));
    if (name.empty()) return notice("references", core::tr("名前の上にカーソルを置いてください"), theme::warning);
    stopSearch();
    panel_.setQueryText(name);
    panel_.clear();
    panel_.setTitle(core::tr("参照を探しています…"), true);
    panel_.reveal(true);
    requestReferences({d->path(), pos, name});
}

void SearchFeature::requestReferences(const References& q) {
    const auto* d = shell_.editor().find(q.file);
    auto* client = shell_.lang ? shell_.lang->clientFor(d) : nullptr;
    if (!client) return;
    shell_.lang->flush();
    client->references(q.file, q.pos, [this, q, n = references_](std::vector<lsp::Location> places) {
        if (n == references_) showReferences(q, std::move(places));
    });
}

// 索引の作成中に出した一覧は足りないことがあるので、できたら 1 回だけ調べ直す
void SearchFeature::pollReferences() {
    const bool ready = shell_.lang && shell_.lang->client() && !shell_.lang->indexing();
    referencePolls_ = ready ? referencePolls_ + 1 : 0;
    if (referencePolls_ < 2) return referenceTimer_.start(kIndexPoll);
    const auto* d = shell_.editor().find(asked_.file);
    if (d && d->lineText(asked_.pos.line).find(asked_.name) != std::string::npos) return requestReferences(asked_);
    panel_.setTitle(core::trf("参照: {} (途中までの一覧。内容が変わったので、もう一度探してください)", asked_.name), false);
}

void SearchFeature::showReferences(const References& q, std::vector<lsp::Location> places) {
    std::ranges::sort(places, before);
    const auto last = std::ranges::unique(places, [](const auto& a, const auto& b) { return !before(a, b) && !before(b, a); });
    places.erase(last.begin(), last.end());
    std::vector<lsp::FileEdit> files;  // ファイルごとの位置
    for (const auto& p : places) {
        if (files.empty() || !core::samePath(files.back().file, p.file)) files.push_back({p.file, {}});
        files.back().edits.push_back({p.range, {}});
    }
    const bool partial = editor::isCppFile(q.file) && shell_.lang && shell_.lang->indexing();
    const std::string title = partial ? core::trf("参照: {} ({}) インデックスの作成中", q.name, places.size())
                                      : core::trf("参照: {} ({})", q.name, places.size());
    readClosed(files, [this, files, q, partial, title, n = references_](const std::vector<std::optional<std::string>>& disk) {
        if (n != references_) return;
        std::vector<FileMatches> list;
        for (size_t i = 0; i < files.size(); ++i) {
            const auto* d = shell_.editor().find(files[i].file);
            std::vector<std::string_view> lines;
            if (!d && disk[i])
                for (size_t at = 0, end = 0; end != std::string::npos; at = end + 1) {
                    end = disk[i]->find('\n', at);
                    std::string_view line = std::string_view(*disk[i]).substr(at, end == std::string::npos ? end : end - at);
                    if (line.ends_with('\r')) line.remove_suffix(1);
                    lines.push_back(line);
                }
            FileMatches f{files[i].file, {}};
            for (const auto& e : files[i].edits) {
                const lsp::Pos a = e.range.start;
                const auto line = static_cast<size_t>(a.line);
                const int length = e.range.end.line == a.line ? e.range.end.col - a.col : 0;
                f.matches.push_back({a.line, a.col, length, d ? d->lineText(a.line) : line < lines.size() ? std::string(lines[line]) : std::string()});
            }
            list.push_back(std::move(f));
        }
        const auto kept = panel_.selection();
        panel_.clear();
        panel_.append(std::move(list));
        if (kept) panel_.select(*kept);
        panel_.setTitle(title, false);
        if (!partial) return;
        asked_ = q;
        referencePolls_ = 0;
        referenceTimer_.start(kIndexPoll);
    });
}

// ---- 整形 ----

void SearchFeature::format() {
    auto* d = readyDocument("format");
    if (!d) return;
    if (d->readOnly()) return notice("format", core::trf("{} は読み取り専用です", fileName(d->path())));
    auto* client = shell_.lang ? shell_.lang->clientFor(d) : nullptr;
    if (!client) return;
    shell_.lang->flush();
    client->format(d->path(), [this, path = d->path(), version = d->version(), n = ++formats_](std::vector<lsp::TextEdit> edits) {
        const auto* now = shell_.editor().find(path);
        if (n != formats_ || !now || now->version() != version || !shell_.lang) return;
        if (edits.empty()) return status(core::tr("フォーマットするところはありません"));
        if (shell_.lang->applyFileEdits({{path, std::move(edits)}})) status(core::tr("フォーマットしました"));
    });
}

// ---- リネーム ----

void SearchFeature::rename() {
    auto* d = readyDocument("rename");
    if (!d) return;
    if (d->readOnly()) return renameFailed(core::trf("{} は読み取り専用です", fileName(d->path())));
    const lsp::Range word = shell_.editor().wordAt(shell_.editor().caret());
    Rename r;
    r.file = d->path();
    r.pos = word.start;
    r.from = d->lineText(word.start.line).substr(static_cast<size_t>(word.start.col), static_cast<size_t>(word.end.col - word.start.col));
    if (!isIdentifier(r.from)) return renameFailed(core::tr("名前の上にカーソルを置いてください"));
    indexTimer_.stop();  // 待っている変更があれば、新しい方に替える
    waiting_.reset();
    ++renames_;
    const auto typed = ui::prompt(shell_.hwnd(), core::trf("{} の新しい名前", r.from), r.from);
    if (!typed) return;
    const size_t a = typed->find_first_not_of(" \t"), b = typed->find_last_not_of(" \t");
    r.to = a == std::string::npos ? std::string() : typed->substr(a, b - a + 1);
    if (r.to.empty() || r.to == r.from) return;
    if (!isIdentifier(r.to)) return renameFailed(core::trf("「{}」は名前に使えません", r.to));
    if (editor::isCppFile(d->path()) && shell_.lang && shell_.lang->indexing()) {  // D26: 索引が揃う前は、ヘッダの宣言などが漏れたまま成功する
        const int choice = ui::confirm(shell_.hwnd(), core::tr("インデックスの作成中です。漏れる可能性があります"),
                                       core::trf("今書き換えると、まだ調べていないファイルの {} が元の名前のまま残ることがあります。", r.from),
                                       {core::tr("待つ"), core::tr("今すぐ書き換える"), core::tr("やめる")});
        if (choice == 0) {
            waiting_ = r;
            readyPolls_ = 0;
            const auto now = [this] {
                if (!waiting_) return;
                indexTimer_.stop();
                requestRename(*std::exchange(waiting_, std::nullopt));
            };
            const auto cancel = [this] {
                indexTimer_.stop();
                waiting_.reset();
            };
            shell_.editor().showNotice({"rename", core::trf("インデックスができしだい、{} を {} に書き換えます", r.from, r.to), theme::info,
                                        {{core::tr("待たずに書き換える"), now}, {core::tr("やめる"), cancel}}, nullptr});
            return indexTimer_.start(kIndexPoll);
        }
        if (choice != 1) return;
    }
    requestRename(r);
}

void SearchFeature::pollIndex() {
    if (!waiting_) return;
    // 終わりの知らせと最後の取り込みが前後しても漏れないよう、2 回続けて「済み」になるまで待つ
    const bool ready = shell_.lang && shell_.lang->client() && !shell_.lang->indexing();
    readyPolls_ = ready ? readyPolls_ + 1 : 0;
    if (readyPolls_ < 2 || ui::activeDialog()) return indexTimer_.start(kIndexPoll);
    shell_.editor().clearNotice("rename");
    requestRename(*std::exchange(waiting_, std::nullopt));
}

void SearchFeature::requestRename(const Rename& r) {
    const auto* d = shell_.editor().find(r.file);
    if (!d) return renameFailed(core::trf("{} が閉じられました", fileName(r.file)));
    auto* client = shell_.lang ? shell_.lang->clientFor(d) : nullptr;
    if (!client) return renameFailed(editor::isCppFile(r.file) ? core::tr("clangd が動いていません") : core::tr("言語サーバーが動いていません"));
    // 待っている間に書き換えられていないか
    const lsp::Range range{r.pos, {r.pos.line, r.pos.col + static_cast<int>(r.from.size())}};
    if (!replacesName(d->text(), {{range, r.to}}, r.from, r.to)) return renameFailed(core::trf("{} の場所が変わりました。もう一度試してください", r.from));
    status(core::tr("名前を変えています…"));
    shell_.lang->flush();
    client->rename(r.file, r.pos, r.to, [this, r, v = versions(), n = ++renames_](std::vector<lsp::FileEdit> edits, const std::string& error) {
        if (n != renames_) return status("");
        if (!error.empty()) return renameFailed(error);
        std::erase_if(edits, [](const lsp::FileEdit& f) { return f.edits.empty(); });
        if (edits.empty()) return renameFailed(core::tr("書き換える場所が見つかりません"));
        received(r, v, std::move(edits));
    });
}

void SearchFeature::received(const Rename& r, const Versions& v, std::vector<lsp::FileEdit> edits) {
    std::string outside;  // 開いていないのにプロジェクトの外にあるものは、知らないうちに書き換えない
    for (const auto& f : edits) {
        const fs::path relative = f.file.lexically_relative(shell_.root());
        if (!shell_.editor().find(f.file) && (relative.empty() || *relative.begin() == L"..")) outside += (outside.empty() ? "" : "\n") + core::pathUtf8(f.file);
    }
    if (!outside.empty() &&
        ui::confirm(shell_.hwnd(), core::tr("プロジェクトの外のファイルも書き換えますか?"), outside, {core::tr("やめる"), core::tr("書き換える")}) != 1)
        return status("");
    readClosed(edits, [this, r, v, edits, n = renames_](const std::vector<std::optional<std::string>>& disk) {
        if (n != renames_) return status("");
        // 書く前に、全部の範囲が今も元の名前であることを確かめる。1 つでも違えば何も書かない
        if (!unchanged(v, edits)) return renameFailed(core::tr("待つ間に内容が変わりました。もう一度試してください"));
        for (size_t i = 0; i < edits.size(); ++i) {
            const auto* d = shell_.editor().find(edits[i].file);
            if (!d && !disk[i]) return renameFailed(core::trf("{} を読み取れません", fileName(edits[i].file)));
            if (!replacesName(d ? d->text() : *disk[i], edits[i].edits, r.from, r.to))
                return renameFailed(core::trf("{} の内容が、解析したときと違います。保存してから、もう一度試してください", fileName(edits[i].file)));
        }
        applyRename(r, edits);
    });
}

void SearchFeature::applyRename(const Rename& r, const std::vector<lsp::FileEdit>& edits) {
    size_t places = 0;
    for (const auto& f : edits) places += f.edits.size();
    const auto closed = std::ranges::count_if(edits, [this](const lsp::FileEdit& f) { return !shell_.editor().find(f.file); });
    if (!shell_.lang || !shell_.lang->applyFileEdits(edits)) return status("");  // 理由は帯に出ている
    undo_ = Done{r, edits};
    const std::string done = core::trf("{} ファイル、{} か所を書き換えました", edits.size(), places);
    status(done);
    if (closed == 0) return;  // 全部開いていれば Ctrl+Z で戻せる
    shell_.editor().showNotice({"rename", core::trf("{}。開いていない {} ファイルは保存済みです", done, closed), theme::info,
                                {{core::tr("元に戻す"), [this] { undoRename(); }}}, nullptr});
}

// 開いている文書は Ctrl+Z でも戻せるが、ディスクに書いたものは戻せないので、逆向きの書き換えを用意する
void SearchFeature::undoRename() {
    if (!undo_) return;
    shell_.editor().clearNotice("rename");
    readClosed(undo_->edits, [this, n = ++renames_](const std::vector<std::optional<std::string>>& disk) {
        if (n == renames_ && undo_) finishUndo(disk);
    });
}

void SearchFeature::finishUndo(const std::vector<std::optional<std::string>>& disk) {
    const Rename& r = undo_->what;
    std::vector<lsp::FileEdit> back;
    size_t places = 0;
    for (size_t i = 0; i < undo_->edits.size(); ++i) {
        const auto& f = undo_->edits[i];
        const auto* d = shell_.editor().find(f.file);
        const std::optional<std::string> text = d ? std::optional(d->text()) : disk[i];
        auto inverse = inverseOf(f.edits, r.from, r.to);
        if (text && replacesName(*text, inverse, r.to, r.from)) {
            places += inverse.size();
            back.push_back({f.file, std::move(inverse)});
        } else if (!text || !replacesName(*text, f.edits, r.from, r.to)) {  // 後者は、Ctrl+Z で戻してあるもの
            return notice("rename", core::trf("{} がその後に変わったので、元に戻せません。何も書き換えていません", fileName(f.file)));
        }
    }
    if (!back.empty() && !shell_.lang) return;
    if (!back.empty() && !shell_.lang->applyFileEdits(back)) return;
    undo_.reset();
    status(core::trf("{} ファイル、{} か所を元に戻しました", back.size(), places));
}

}  // namespace

std::unique_ptr<Feature> makeSearchFeature(Shell& shell) { return std::make_unique<SearchFeature>(shell); }

}  // namespace app
