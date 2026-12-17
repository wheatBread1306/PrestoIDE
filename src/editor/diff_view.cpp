// 左右並置の差分ビュー実装: 上の帯 (題・件数・移動・承諾/拒否) + 2 枚の Scintilla
#include "editor/diff_view.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

#include "core/i18n.h"
#include "editor/file_text.h"
#include "editor/line_align.h"
#include "editor/sci.h"
#include "editor/worker.h"
#include "ui/controls.h"
#include "ui/theme.h"

#pragma warning(push, 0)
#include "Scintilla.h"
#pragma warning(pop)

namespace editor {

namespace theme = ui::theme;

namespace {

constexpr int kMarkDeleted = 0;
constexpr int kMarkAdded = 1;
constexpr int kMarkModified = 2;
constexpr int kMarkActiveBar = 3;
constexpr int kFillerStyle = 249;  // STYLE_LASTPREDEFINED (39) 以降、kInlayHintStyle (250) と重ならない番号
constexpr UINT_PTR kDiffTimer = 1;
constexpr UINT kDiffDebounceMs = 150;
constexpr size_t kAsyncThresholdBytes = 32768;

std::string makeFillerText(int lines) {
    if (lines <= 0) return {};
    std::string s;
    s.reserve(static_cast<size_t>(lines) * 2);
    for (int i = 0; i < lines; ++i) {
        if (i > 0) s.push_back('\n');
        s.push_back(' ');
    }
    return s;
}

std::string getSciText(HWND h) {
    const LRESULT len = sci(h, SCI_GETLENGTH);
    if (len <= 0) return {};
    std::string s(static_cast<size_t>(len), '\0');
    Sci_TextRangeFull tr{};
    tr.chrg.cpMin = 0;
    tr.chrg.cpMax = static_cast<Sci_PositionCR>(len);
    tr.lpstrText = s.data();
    sci(h, SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&tr));
    return s;
}

void setSciText(HWND h, std::string_view text, bool readOnly) {
    sci(h, SCI_SETREADONLY, 0);
    sci(h, SCI_CLEARALL);
    if (!text.empty()) {
        sci(h, SCI_ADDTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
    }
    sci(h, SCI_EMPTYUNDOBUFFER);
    sci(h, SCI_SETEMPTYSELECTION, 0);
    sci(h, SCI_SETREADONLY, readOnly ? 1 : 0);
}

class DiffViewImpl : public DiffView {
public:
    DiffViewImpl(HWND parent, core::Post post, DiffOptions options)
        : DiffView(parent),
          post_(std::move(post)),
          leftTitle_(std::move(options.leftTitle)),
          rightTitle_(std::move(options.rightTitle)),
          editableRight_(options.editableRight),
          showDecisionButtons_(options.showDecisionButtons),
          filePath_(std::move(options.filePath)) {
        leftSci_ = createSci(hwnd());
        rightSci_ = createSci(hwnd());
        if (!leftSci_ || !rightSci_) {
            throw std::runtime_error(core::tr("Scintilla のウィンドウを作れません"));
        }

        const Language lang = languageOf(filePath_);
        setupPane(leftSci_, lang, true);
        setupPane(rightSci_, lang, !editableRight_);

        setTexts(std::move(options.leftText), std::move(options.rightText));
        layout();
    }

    ~DiffViewImpl() override {
        alive_->store(false);
        stopTimer(kDiffTimer);
        if (!hoverId_.empty()) ui::hideTip();
    }

    std::string rightText() const override { return getSciText(rightSci_); }

    void setTexts(std::string leftText, std::string rightText) override {
        stopTimer(kDiffTimer);
        leftText_ = std::move(leftText);

        suppressModified_ = true;
        setSciText(leftSci_, leftText_, true);
        setSciText(rightSci_, rightText, !editableRight_);
        suppressModified_ = false;

        updateMargins(leftSci_);
        updateMargins(rightSci_);
        currentHunk_ = -1;
        scheduleDiff(leftText_, std::move(rightText));
    }

    int changeCount() const override { return static_cast<int>(hunks_.size()); }

    void goChange(int delta) override {
        if (hunks_.empty()) {
            currentHunk_ = -1;
            updateActiveBar();
            invalidate();
            return;
        }
        const int n = static_cast<int>(hunks_.size());
        if (currentHunk_ < 0) {
            currentHunk_ = delta < 0 ? n - 1 : 0;
        } else if (delta != 0) {
            currentHunk_ = ((currentHunk_ + delta) % n + n) % n;
        }
        updateActiveBar();
        scrollToHunk(currentHunk_);
        invalidate();
    }

    json::Value testState() const override {
        json::Value v = json::Value::makeObject();
        v.set("changeCount", changeCount());
        v.set("currentChange", currentHunk_);
        v.set("leftLines", logicalLeftLines_);
        v.set("rightLines", logicalRightLines_);
        v.set("leftTitle", leftTitle_);
        v.set("rightTitle", rightTitle_);
        v.set("editableRight", editableRight_);
        v.set("showDecisionButtons", showDecisionButtons_);
        v.set("computing", computing_);
        v.set("fallback", fallback_);
        v.set("leftFirstVisible", static_cast<int>(sci(leftSci_, SCI_GETFIRSTVISIBLELINE)));
        v.set("rightFirstVisible", static_cast<int>(sci(rightSci_, SCI_GETFIRSTVISIBLELINE)));
        v.set("leftXOffset", static_cast<int>(sci(leftSci_, SCI_GETXOFFSET)));
        v.set("rightXOffset", static_cast<int>(sci(rightSci_, SCI_GETXOFFSET)));
        return v;
    }

    void press(std::string_view id) override {
        if (id == "prev") {
            goChange(-1);
        } else if (id == "next") {
            goChange(1);
        } else if (id == "accept") {
            if (showDecisionButtons_ && onDecision) onDecision(true);
        } else if (id == "reject") {
            if (showDecisionButtons_ && onDecision) onDecision(false);
        }
    }

protected:
    void paint(ui::Canvas& c) override {
        const ui::Rect r = client();
        const float barH = theme::tabHeight;
        c.fill(r, theme::editorBg);
        c.fill({0, 0, r.w, barH}, theme::panelBg);
        c.line(0, barH - 0.5f, r.w, barH - 0.5f, theme::border);

        // 左右ペインの区切り線
        const float mid = std::floor(r.w * 0.5f);
        if (r.h > barH) {
            c.line(mid + 0.5f, barH, mid + 0.5f, r.h, theme::border);
        }

        const auto hl = headerLayout();
        // 左側の題
        if (hl.titleRect.w > 4) {
            c.text(headerTitle(), hl.titleRect, theme::text);
        }
        // 件数
        if (hl.countRect.w > 4) {
            c.text(countLabel(), hl.countRect, theme::textDim, ui::Font::UiSmall, ui::Align::Right);
        }
        // ボタン
        for (const auto& b : hl.buttons) {
            const bool hovered = hoverId_ == b.id && b.enabled;
            if (b.primary) {
                c.fill(b.rect, hovered ? theme::link : theme::accent, 4);
            } else if (!b.label.empty()) {
                c.fill(b.rect, hovered ? theme::hover : theme::border, 4);
            } else if (hovered) {
                c.fill(b.rect, theme::hover, 4);
            }
            const ui::Color fg = !b.enabled ? theme::textDisabled : theme::text;
            if (b.icon != ui::Icon::None) {
                c.icon(b.icon, b.rect, fg, 12);
            } else {
                c.text(b.label, b.rect, fg, ui::Font::UiSmall, ui::Align::Center);
            }
        }
    }

    void layout() override {
        if (!leftSci_ || !rightSci_) return;
        RECT rc{};
        GetClientRect(hwnd(), &rc);
        const int top = px(theme::tabHeight);
        const int h = std::max<int>(rc.bottom - top, 0);
        const int sep = std::max(px(1), 1);
        const int leftW = std::max<int>((rc.right - sep) / 2, 0);
        const int rightX = leftW + sep;
        const int rightW = std::max<int>(rc.right - rightX, 0);

        SetWindowPos(leftSci_, nullptr, 0, top, leftW, h, SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(rightSci_, nullptr, rightX, top, rightW, h, SWP_NOZORDER | SWP_NOACTIVATE);
        updateMargins(leftSci_);
        updateMargins(rightSci_);
        invalidate();
    }

    void mouse(const ui::MouseEvent& e) override {
        using Kind = ui::MouseEvent::Kind;
        const auto hl = headerLayout();
        std::string hitId;
        std::string hitTip;
        ui::Rect hitRect;
        bool hitEnabled = false;
        if (e.kind != Kind::Leave) {
            for (const auto& b : hl.buttons) {
                if (b.rect.contains(e.x, e.y)) {
                    hitId = b.id;
                    hitTip = b.tip;
                    hitRect = b.rect;
                    hitEnabled = b.enabled;
                    break;
                }
            }
        }

        if (hitId != hoverId_) {
            hoverId_ = hitId;
            invalidate();
            ui::hideTip();
            if (!hitTip.empty()) {
                POINT p{px(hitRect.x), px(hitRect.y + hitRect.h + 4)};
                ClientToScreen(hwnd(), &p);
                ui::showTip(GetAncestor(hwnd(), GA_ROOT), p, hitTip, {.above = false});
            }
        }

        if ((e.kind == Kind::Down || e.kind == Kind::DoubleClick) && e.button == ui::MouseEvent::Button::Left) {
            if (!hitId.empty() && hitEnabled) {
                ui::hideTip();
                press(hitId);
            }
        }
    }

    void onTimer(UINT_PTR id) override {
        if (id != kDiffTimer) return;
        stopTimer(kDiffTimer);
        scheduleDiff(leftText_, getSciText(rightSci_));
    }

    bool message(UINT m, WPARAM, LPARAM l, LRESULT& result) override {
        if (m == WM_SETFOCUS) {
            if (rightSci_) SetFocus(rightSci_);
            result = 0;
            return true;
        }
        if (m != WM_NOTIFY) return false;
        const auto& n = *reinterpret_cast<const SCNotification*>(l);
        const HWND from = static_cast<HWND>(n.nmhdr.hwndFrom);
        if (from != leftSci_ && from != rightSci_) return false;

        if (n.nmhdr.code == SCN_UPDATEUI && (n.updated & (SC_UPDATE_V_SCROLL | SC_UPDATE_H_SCROLL))) {
            syncScrollFrom(from, n.updated);
        } else if (n.nmhdr.code == SCN_ZOOM) {
            syncZoomFrom(from);
        } else if (n.nmhdr.code == SCN_MODIFIED && from == rightSci_ && !suppressModified_) {
            if (n.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT)) {
                updateMargins(rightSci_);
                startTimer(kDiffTimer, kDiffDebounceMs);
            }
        }
        result = 0;
        return true;
    }

private:
    struct HeaderButton {
        ui::Rect rect;
        std::string id;
        std::string label;
        std::string tip;
        ui::Icon icon = ui::Icon::None;
        bool primary = false;
        bool enabled = true;
    };

    struct HeaderLayout {
        ui::Rect titleRect;
        ui::Rect countRect;
        std::vector<HeaderButton> buttons;
    };

    void setupPane(HWND h, Language lang, bool readOnly) {
        applyLanguage(h, lang);
        // 空白注記用のスタイル (applyStyles の STYLECLEARALL 後に設定)
        sci(h, SCI_STYLESETBACK, kFillerStyle, static_cast<LPARAM>(theme::diffFillerBg.ref()));
        sci(h, SCI_STYLESETFORE, kFillerStyle, static_cast<LPARAM>(theme::diffFillerBg.ref()));
        sci(h, SCI_ANNOTATIONSETVISIBLE, ANNOTATION_STANDARD);

        sci(h, SCI_SETWRAPMODE, SC_WRAP_NONE);
        sci(h, SCI_SETCARETLINEVISIBLE, 0);

        for (WPARAM m = 0; m < 5; ++m) {
            sci(h, SCI_SETMARGINMASKN, m, 0);
            sci(h, SCI_SETMARGINWIDTHN, m, 0);
        }
        sci(h, SCI_SETMARGINTYPEN, 0, SC_MARGIN_NUMBER);
        sci(h, SCI_SETMARGINTYPEN, 1, SC_MARGIN_COLOUR);
        sci(h, SCI_SETMARGINBACKN, 1, static_cast<LPARAM>(theme::editorBg.ref()));
        sci(h, SCI_SETMARGINMASKN, 1, 1u << kMarkActiveBar);

        auto defineBgMarker = [&](int id, ui::Color bg) {
            sci(h, SCI_MARKERDEFINE, static_cast<WPARAM>(id), SC_MARK_BACKGROUND);
            sci(h, SCI_MARKERSETBACK, static_cast<WPARAM>(id), static_cast<LPARAM>(bg.ref()));
        };
        defineBgMarker(kMarkDeleted, theme::diffDeletedBg);
        defineBgMarker(kMarkAdded, theme::diffAddedBg);
        defineBgMarker(kMarkModified, theme::diffModifiedBg);
        sci(h, SCI_MARKERDEFINE, kMarkActiveBar, SC_MARK_FULLRECT);
        sci(h, SCI_MARKERSETFORE, kMarkActiveBar, static_cast<LPARAM>(theme::accent.ref()));
        sci(h, SCI_MARKERSETBACK, kMarkActiveBar, static_cast<LPARAM>(theme::accent.ref()));

        if (readOnly) {
            sci(h, SCI_SETMODEVENTMASK, 0);
            sci(h, SCI_SETUNDOCOLLECTION, 0);
            sci(h, SCI_SETREADONLY, 1);
        } else {
            sci(h, SCI_SETMODEVENTMASK, SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT);
            sci(h, SCI_SETUNDOCOLLECTION, 1);
            sci(h, SCI_SETREADONLY, 0);
        }
    }

    void updateMargins(HWND h) {
        if (!h) return;
        const int lines = std::max<int>(static_cast<int>(sci(h, SCI_GETLINECOUNT)), 1);
        const int digits = std::max<int>(static_cast<int>(std::to_string(lines).size()), 2);
        const std::string sample(static_cast<size_t>(digits), '9');
        const LRESULT numW = sci(h, SCI_TEXTWIDTH, STYLE_LINENUMBER, reinterpret_cast<LPARAM>(sample.c_str())) + px(10);
        sci(h, SCI_SETMARGINWIDTHN, 0, numW);
        sci(h, SCI_SETMARGINWIDTHN, 1, std::max(px(4), 3));
    }

    void scheduleDiff(std::string left, std::string right) {
        const uint64_t gen = ++generation_;
        if (!post_ || left.size() + right.size() < kAsyncThresholdBytes) {
            computing_ = false;
            applyDiff(alignLines(left, right));
            return;
        }
        computing_ = true;
        invalidate();
        auto alive = alive_;
        auto post = post_;
        worker_.add([this, alive = std::move(alive), post = std::move(post), gen, left = std::move(left), right = std::move(right)]() mutable {
            DiffResult res = alignLines(left, right);
            post([this, alive = std::move(alive), gen, res = std::move(res)]() mutable {
                if (!alive->load() || gen != generation_) return;
                computing_ = false;
                applyDiff(std::move(res));
            });
        });
    }

    void applyDiff(DiffResult res) {
        hunks_ = std::move(res.hunks);
        logicalLeftLines_ = res.leftLines;
        logicalRightLines_ = res.rightLines;
        fallback_ = res.fallback;

        if (hunks_.empty()) {
            currentHunk_ = -1;
        } else if (currentHunk_ >= static_cast<int>(hunks_.size())) {
            currentHunk_ = static_cast<int>(hunks_.size()) - 1;
        }

        const int leftTotal = static_cast<int>(sci(leftSci_, SCI_GETLINECOUNT));
        const int rightTotal = static_cast<int>(sci(rightSci_, SCI_GETLINECOUNT));

        SendMessageW(leftSci_, WM_SETREDRAW, FALSE, 0);
        SendMessageW(rightSci_, WM_SETREDRAW, FALSE, 0);

        sci(leftSci_, SCI_MARKERDELETEALL, static_cast<WPARAM>(-1));
        sci(rightSci_, SCI_MARKERDELETEALL, static_cast<WPARAM>(-1));
        sci(leftSci_, SCI_ANNOTATIONCLEARALL);
        sci(rightSci_, SCI_ANNOTATIONCLEARALL);

        // 各行に足す空白注記の行数を集計してからまとめて設定する
        std::vector<int> leftFill(static_cast<size_t>(std::max(leftTotal, 1)), 0);
        std::vector<int> rightFill(static_cast<size_t>(std::max(rightTotal, 1)), 0);

        auto addMark = [](HWND h, int start, int count, int total, int marker) {
            const int end = std::min(start + count, total);
            for (int line = std::max(start, 0); line < end; ++line) {
                sci(h, SCI_MARKERADD, static_cast<WPARAM>(line), marker);
            }
        };

        for (const auto& h : hunks_) {
            if (h.leftCount > 0 && h.rightCount == 0) {
                addMark(leftSci_, h.leftStart, h.leftCount, leftTotal, kMarkDeleted);
                const int pad = logicalRightLines_ == 0 ? std::max(h.leftCount - 1, 0) : h.leftCount;
                if (pad > 0) {
                    const int anchor = std::clamp(h.rightStart > 0 ? h.rightStart - 1 : 0, 0, static_cast<int>(rightFill.size()) - 1);
                    rightFill[static_cast<size_t>(anchor)] += pad;
                }
            } else if (h.leftCount == 0 && h.rightCount > 0) {
                addMark(rightSci_, h.rightStart, h.rightCount, rightTotal, kMarkAdded);
                const int pad = logicalLeftLines_ == 0 ? std::max(h.rightCount - 1, 0) : h.rightCount;
                if (pad > 0) {
                    const int anchor = std::clamp(h.leftStart > 0 ? h.leftStart - 1 : 0, 0, static_cast<int>(leftFill.size()) - 1);
                    leftFill[static_cast<size_t>(anchor)] += pad;
                }
            } else if (h.leftCount > 0 && h.rightCount > 0) {
                addMark(leftSci_, h.leftStart, h.leftCount, leftTotal, kMarkModified);
                addMark(rightSci_, h.rightStart, h.rightCount, rightTotal, kMarkModified);
                if (h.leftCount > h.rightCount) {
                    const int anchor = std::clamp(h.rightStart + h.rightCount - 1, 0, static_cast<int>(rightFill.size()) - 1);
                    rightFill[static_cast<size_t>(anchor)] += h.leftCount - h.rightCount;
                } else if (h.rightCount > h.leftCount) {
                    const int anchor = std::clamp(h.leftStart + h.leftCount - 1, 0, static_cast<int>(leftFill.size()) - 1);
                    leftFill[static_cast<size_t>(anchor)] += h.rightCount - h.leftCount;
                }
            }
        }

        auto applyFill = [](HWND h, const std::vector<int>& fill) {
            for (size_t line = 0; line < fill.size(); ++line) {
                if (fill[line] <= 0) continue;
                const std::string text = makeFillerText(fill[line]);
                sci(h, SCI_ANNOTATIONSETSTYLE, static_cast<WPARAM>(line), kFillerStyle);
                sci(h, SCI_ANNOTATIONSETTEXT, static_cast<WPARAM>(line), reinterpret_cast<LPARAM>(text.c_str()));
            }
        };
        applyFill(leftSci_, leftFill);
        applyFill(rightSci_, rightFill);

        updateActiveBar();

        SendMessageW(leftSci_, WM_SETREDRAW, TRUE, 0);
        SendMessageW(rightSci_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(leftSci_, nullptr, FALSE);
        InvalidateRect(rightSci_, nullptr, FALSE);
        invalidate();
    }

    void updateActiveBar() {
        sci(leftSci_, SCI_MARKERDELETEALL, kMarkActiveBar);
        sci(rightSci_, SCI_MARKERDELETEALL, kMarkActiveBar);
        if (currentHunk_ < 0 || currentHunk_ >= static_cast<int>(hunks_.size())) return;
        const DiffHunk& h = hunks_[static_cast<size_t>(currentHunk_)];
        const int leftTotal = static_cast<int>(sci(leftSci_, SCI_GETLINECOUNT));
        const int rightTotal = static_cast<int>(sci(rightSci_, SCI_GETLINECOUNT));

        if (h.leftCount > 0) {
            const int end = std::min(h.leftStart + h.leftCount, leftTotal);
            for (int line = std::max(h.leftStart, 0); line < end; ++line) {
                sci(leftSci_, SCI_MARKERADD, static_cast<WPARAM>(line), kMarkActiveBar);
            }
        }
        if (h.rightCount > 0) {
            const int end = std::min(h.rightStart + h.rightCount, rightTotal);
            for (int line = std::max(h.rightStart, 0); line < end; ++line) {
                sci(rightSci_, SCI_MARKERADD, static_cast<WPARAM>(line), kMarkActiveBar);
            }
        }
    }

    void scrollToHunk(int index) {
        if (index < 0 || index >= static_cast<int>(hunks_.size())) return;
        const DiffHunk& h = hunks_[static_cast<size_t>(index)];
        const int leftTotal = std::max<int>(static_cast<int>(sci(leftSci_, SCI_GETLINECOUNT)), 1);
        const int rightTotal = std::max<int>(static_cast<int>(sci(rightSci_, SCI_GETLINECOUNT)), 1);

        LRESULT vis = 0;
        if (h.rightCount > 0) {
            const int line = std::clamp(h.rightStart, 0, rightTotal - 1);
            vis = sci(rightSci_, SCI_VISIBLEFROMDOCLINE, static_cast<WPARAM>(line));
        } else {
            const int line = std::clamp(h.leftStart, 0, leftTotal - 1);
            vis = sci(leftSci_, SCI_VISIBLEFROMDOCLINE, static_cast<WPARAM>(line));
        }
        const LRESULT screenLines = std::max<LRESULT>(sci(rightSci_, SCI_LINESONSCREEN), 1);
        const LRESULT top = std::max<LRESULT>(0, vis - screenLines / 4);

        syncingScroll_ = true;
        sci(leftSci_, SCI_SETFIRSTVISIBLELINE, static_cast<WPARAM>(top));
        sci(rightSci_, SCI_SETFIRSTVISIBLELINE, static_cast<WPARAM>(top));
        const int caretLine = std::clamp(h.rightStart, 0, rightTotal - 1);
        sci(rightSci_, SCI_SETEMPTYSELECTION, static_cast<WPARAM>(sci(rightSci_, SCI_POSITIONFROMLINE, static_cast<WPARAM>(caretLine))));
        syncingScroll_ = false;
    }

    void syncScrollFrom(HWND src, int updated) {
        if (syncingScroll_) return;
        const HWND dst = src == leftSci_ ? rightSci_ : leftSci_;
        syncingScroll_ = true;
        if (updated & SC_UPDATE_V_SCROLL) {
            const LRESULT first = sci(src, SCI_GETFIRSTVISIBLELINE);
            if (sci(dst, SCI_GETFIRSTVISIBLELINE) != first) {
                sci(dst, SCI_SETFIRSTVISIBLELINE, static_cast<WPARAM>(first));
            }
        }
        if (updated & SC_UPDATE_H_SCROLL) {
            const LRESULT x = sci(src, SCI_GETXOFFSET);
            if (sci(dst, SCI_GETXOFFSET) != x) {
                sci(dst, SCI_SETXOFFSET, static_cast<WPARAM>(x));
            }
        }
        syncingScroll_ = false;
    }

    void syncZoomFrom(HWND src) {
        if (syncingZoom_) return;
        const HWND dst = src == leftSci_ ? rightSci_ : leftSci_;
        syncingZoom_ = true;
        const LRESULT z = sci(src, SCI_GETZOOM);
        if (sci(dst, SCI_GETZOOM) != z) {
            sci(dst, SCI_SETZOOM, static_cast<WPARAM>(z));
        }
        updateMargins(leftSci_);
        updateMargins(rightSci_);
        syncingZoom_ = false;
    }

    std::string headerTitle() const {
        if (leftTitle_.empty()) return rightTitle_;
        if (rightTitle_.empty() || leftTitle_ == rightTitle_) return leftTitle_;
        return leftTitle_ + " → " + rightTitle_;
    }

    std::string countLabel() const {
        if (computing_) return core::tr("計算中…");
        if (hunks_.empty()) return core::tr("変更はありません");
        if (currentHunk_ >= 0) {
            return std::to_string(currentHunk_ + 1) + "/" + std::to_string(hunks_.size());
        }
        return core::trf("{} 件の変更", hunks_.size());
    }

    HeaderLayout headerLayout() const {
        HeaderLayout hl;
        const float w = client().w;
        const float barH = theme::tabHeight;
        const float btnH = 24.0f;
        const float btnY = std::floor((barH - btnH) * 0.5f);
        float x = w - 8.0f;

        if (showDecisionButtons_) {
            const std::string rejectText = core::tr("拒否");
            const float rejectW = std::max(56.0f, std::ceil(ui::measureText(rejectText, ui::Font::UiSmall)) + 20.0f);
            x -= rejectW;
            hl.buttons.push_back({{x, btnY, rejectW, btnH}, "reject", rejectText, {}, ui::Icon::None, false, true});
            x -= 6.0f;

            const std::string acceptText = core::tr("承諾");
            const float acceptW = std::max(56.0f, std::ceil(ui::measureText(acceptText, ui::Font::UiSmall)) + 20.0f);
            x -= acceptW;
            hl.buttons.push_back({{x, btnY, acceptW, btnH}, "accept", acceptText, {}, ui::Icon::None, true, true});
            x -= 10.0f;
        }

        const bool hasChanges = !hunks_.empty();
        x -= btnH;
        hl.buttons.push_back({{x, btnY, btnH, btnH}, "next", {}, core::tr("次の変更"), ui::Icon::ChevronDown, false, hasChanges});
        x -= 4.0f;
        x -= btnH;
        hl.buttons.push_back({{x, btnY, btnH, btnH}, "prev", {}, core::tr("前の変更"), ui::Icon::ChevronUp, false, hasChanges});
        x -= 8.0f;

        const float countW = std::min(std::max(std::ceil(ui::measureText(countLabel(), ui::Font::UiSmall)) + 8.0f, 64.0f), 140.0f);
        x -= countW;
        hl.countRect = {x, 0, countW, barH};
        x -= 12.0f;

        hl.titleRect = {12.0f, 0, std::max(x - 12.0f, 0.0f), barH};
        return hl;
    }

    core::Post post_;
    std::string leftTitle_;
    std::string rightTitle_;
    std::string leftText_;
    bool editableRight_ = false;
    bool showDecisionButtons_ = false;
    std::filesystem::path filePath_;

    HWND leftSci_ = nullptr;
    HWND rightSci_ = nullptr;
    std::vector<DiffHunk> hunks_;
    int logicalLeftLines_ = 0;
    int logicalRightLines_ = 0;
    int currentHunk_ = -1;
    bool computing_ = false;
    bool fallback_ = false;
    bool suppressModified_ = false;
    bool syncingScroll_ = false;
    bool syncingZoom_ = false;
    std::string hoverId_;

    uint64_t generation_ = 0;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    Worker worker_;  // 最後に置く (先に破棄してスレッドを止める)
};

}  // namespace

std::unique_ptr<DiffView> DiffView::create(HWND parent, core::Post post, DiffOptions options) {
    return std::make_unique<DiffViewImpl>(parent, std::move(post), std::move(options));
}

}  // namespace editor
