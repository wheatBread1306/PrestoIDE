// Document の実装。Scintilla の文書 1 つを持ち、操作は「今それを映しているウィンドウ」を通して行う
#pragma once
#include <cstdint>
#include <functional>

#include "editor/editor_area.h"

struct SCNotification;

namespace editor {

// 指標 (indicator) とマーカーの番号
namespace ids {
inline constexpr int squiggle = 8;    // +0 Error, +1 Warning, +2 Info, +3 Hint
inline constexpr int textColor = 12;
inline constexpr int find = 13;
inline constexpr int occurrence = 14;
inline constexpr int breakpoint = 0;  // Mark の順に 3 つ
inline constexpr int tint = 3;        // setTints の色。10 色まで (アセンブリとの対応づけが使う)
inline constexpr int tintCount = 10;
inline constexpr int background = 13;  // setBackgrounds の色。文書ごとに 10 色まで (プラグインなどが付ける行の背景)
inline constexpr int backgroundCount = 10;
inline constexpr int frameLine = 23, execLine = 24;  // 番号の大きい方が上に塗られる
inline constexpr int execArrow = 25;
inline constexpr int gitAdded = 26, gitModified = 27, gitDeleted = 28;  // 行番号の隣の変更マーカー
inline constexpr unsigned marginMask = 0b111u | 1u << execArrow;
inline constexpr unsigned gitMask = 1u << gitAdded | 1u << gitModified | 1u << gitDeleted;
}  // namespace ids

uint64_t hashBytes(std::string_view bytes);

class DocumentImpl : public Document {
public:
    struct Host {  // 編集画面が用意する
        std::function<HWND(DocumentImpl*)> view;       // この文書を映しているウィンドウ (無ければ裏のウィンドウに映す)
        std::function<int(ui::Color)> tintMarker;      // その色の背景マーカーの番号
        std::function<void(DocumentImpl*)> changed;    // 内容が変わった
        std::function<void(DocumentImpl*)> decorated;  // 印か背景が変わった
        std::function<void(DocumentImpl*)> hintsChanged;  // 型ヒントが変わった
    };
    DocumentImpl(Host& host, HWND anyView, std::filesystem::path path, FileText text, uint64_t diskHash, bool readOnly);
    ~DocumentImpl() override;  // どのウィンドウにも映っていないこと

    const std::filesystem::path& path() const override { return path_; }
    const std::string& languageId() const override { return languageId_; }
    std::string text() const override;
    int version() const override { return version_; }
    bool dirty() const override { return dirty_; }
    bool readOnly() const override { return readOnly_; }
    Encoding encoding() const override { return encoding_; }
    Eol eol() const override { return eol_; }
    int lineCount() const override;
    std::string lineText(int line) const override;
    void applyEdits(std::vector<lsp::TextEdit> edits) override;
    void setSquiggles(std::vector<Squiggle> list) override;
    void setTextColors(std::vector<TextColor> list) override;
    void setTints(std::vector<LineTint> list) override;
    void setBackgrounds(std::vector<LineTint> list) override;
    std::vector<LineTint> backgrounds() const override;
    void defineBackgroundMarkers(HWND v) const;  // 行の背景の色を、このウィンドウの印に結びつける。文書を映すときにも呼ぶ
    void setHints(std::vector<InlayHint> list) override;
    const std::vector<InlayHint>& hints() const override { return hints_; }
    void setMarks(Mark kind, const std::vector<int>& lines) override;
    std::vector<int> marks(Mark kind) const override;

    void* sciDoc() const { return doc_; }
    Language language() const { return language_; }
    void refreshLanguage();
    void onNotify(const SCNotification& n, bool visible);  // SCN_MODIFIED と SCN_SAVEPOINT*
    void beginBatch() { ++batch_; }                        // 途中の changed をまとめる
    void endBatch();
    void replaceAll(const std::string& text);  // 外での変更の取り込み。変わった所だけを置き換える
    void markSaved(Encoding e, uint64_t hash);
    json::Value decorations() const;  // テスト用: squiggles marks tints
    std::vector<int> diagnosticLines(lsp::Severity severity) const;

    uint64_t diskHash = 0;
    bool missing = false;
    std::vector<LineChange> changes;
    // 映っていない間の位置 (バイト)
    long long caret = 0, anchor = 0;
    int firstLine = 0, xOffset = 0;

private:
    struct Span {
        long long start, end;
        lsp::Severity severity;
    };
    HWND view() const { return host_.view(const_cast<DocumentImpl*>(this)); }
    std::vector<int> markerLines(unsigned mask) const;

    Host& host_;
    HWND anyView_;
    void* doc_ = nullptr;
    std::filesystem::path path_;
    Encoding encoding_;
    Eol eol_;
    Language language_;
    std::string languageId_;
    bool readOnly_, dirty_ = false, loading_ = true;
    int version_ = 1, batch_ = 0;
    bool batchChanged_ = false;
    std::vector<Span> squiggles_;
    std::vector<InlayHint> hints_;
    std::vector<uint32_t> backgroundPalette_;  // background + i の印の色 (0xRRGGBB)
};

// 位置の変換。範囲外は近い所に丸める
long long posOf(HWND sci, lsp::Pos p);
lsp::Pos posAt(HWND sci, long long pos);

}  // namespace editor
