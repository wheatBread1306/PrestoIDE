// DSP スコープの画面 (レイアウト、描画、当たり判定の登録)。上部の部品もすべて Direct2D で自前に描く。
#pragma once

#include <cmath>
#include <cstdarg>
#include <cwchar>

#include "app_state.h"
#include "worker.h"

namespace scope {

constexpr double kFreqMin = 20.0;
constexpr double kFreqMax = 20000.0;

inline std::wstring wfmt(const wchar_t* fmt, ...) {
    wchar_t buf[256]{};
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _TRUNCATE, fmt, ap);
    va_end(ap);
    return buf;
}

inline bool inRect(const D2D1_RECT_F& r, int x, int y) {
    const float fx = F(x);
    const float fy = F(y);
    return fx >= r.left && fx < r.right && fy >= r.top && fy < r.bottom;
}

inline D2D1_RECT_F rectWH(float x, float y, float w, float h) { return D2D1::RectF(x, y, x + w, y + h); }

inline bool hovered(const AppState& st, const D2D1_RECT_F& r) { return inRect(r, st.mouseX, st.mouseY); }

inline void addHit(AppState& st, const D2D1_RECT_F& r, HitId id, int a = 0, int b = 0) {
    Hit h;
    h.rect = r;
    h.id = id;
    h.a = a;
    h.b = b;
    st.hits.push_back(h);
}

// ---- 部品 ----

inline void drawButton(AppState& st, const D2D1_RECT_F& rc, const std::wstring& label, HitId id, int a, bool enabled,
                       bool active, bool sm = false) {
    Renderer& r = st.render;
    const float s = r.scale;
    uint32_t bg = col::button;
    if (active) bg = col::selected;
    else if (enabled && hovered(st, rc)) bg = col::buttonHover;
    r.fillRound(rc, 3.0f * s, bg);
    r.text(sm ? r.smC.Get() : r.bodyC.Get(), label, rc, enabled ? col::text : col::faint);
    if (enabled) addHit(st, rc, id, a);
}

// 印と文字のボタン (印は左。文字の記号は使わない)
inline float iconButtonWidth(AppState& st, const std::wstring& label) {
    Renderer& r = st.render;
    return r.textWidth(r.body.Get(), label) + 40.0f * r.scale;
}
inline void drawIconLabelButton(AppState& st, const D2D1_RECT_F& rc, Renderer::Icon icon, const std::wstring& label, HitId id,
                                bool enabled, bool active) {
    Renderer& r = st.render;
    const float s = r.scale;
    uint32_t bg = col::button;
    if (active) bg = col::selected;
    else if (enabled && hovered(st, rc)) bg = col::buttonHover;
    r.fillRound(rc, 3.0f * s, bg);
    const uint32_t fg = enabled ? col::text : col::faint;
    r.icon(icon, D2D1::Point2F(rc.left + 15.0f * s, (rc.top + rc.bottom) * 0.5f), fg);
    r.text(r.body.Get(), label, D2D1::RectF(rc.left + 28.0f * s, rc.top, rc.right - 8.0f * s, rc.bottom), fg);
    if (enabled) addHit(st, rc, id, 0);
}

// 入り切りの部品 (四角の枠と、入っているときのチェック)
inline float checkWidth(AppState& st, const std::wstring& label) {
    Renderer& r = st.render;
    return r.textWidth(r.body.Get(), label) + 36.0f * r.scale;
}
inline void drawCheck(AppState& st, const D2D1_RECT_F& rc, const std::wstring& label, HitId id, bool on) {
    Renderer& r = st.render;
    const float s = r.scale;
    if (hovered(st, rc)) r.fillRound(rc, 3.0f * s, col::buttonHover);
    const float cy = (rc.top + rc.bottom) * 0.5f;
    const D2D1_RECT_F box = D2D1::RectF(rc.left + 8.0f * s, cy - 7.0f * s, rc.left + 22.0f * s, cy + 7.0f * s);
    if (on) {
        r.fillRound(box, 2.5f * s, col::accent);
        r.icon(Renderer::Icon::Check, D2D1::Point2F((box.left + box.right) * 0.5f, cy), col::text);
    } else {
        r.frameRound(box, 2.5f * s, col::muted, 1.2f * s);
    }
    r.text(r.body.Get(), label, D2D1::RectF(box.right + 7.0f * s, rc.top, rc.right - 4.0f * s, rc.bottom), col::text);
    addHit(st, rc, id, 0);
}

// グラフの見出しの小さな印のボタン (ふだんは面を持たず、乗せたときだけ面を出す)
inline void drawPaneIconButton(AppState& st, const D2D1_RECT_F& rc, Renderer::Icon icon, HitId id, int paneIdx) {
    Renderer& r = st.render;
    const float s = r.scale;
    const bool hot = hovered(st, rc);
    if (hot) r.fillRound(rc, 3.0f * s, col::buttonHover);
    r.icon(icon, D2D1::Point2F((rc.left + rc.right) * 0.5f, (rc.top + rc.bottom) * 0.5f), hot ? col::text : col::muted);
    addHit(st, rc, id, paneIdx);
}

inline void drawCombo(AppState& st, const D2D1_RECT_F& rc, ComboId id, const std::wstring& label, bool enabled) {
    Renderer& r = st.render;
    const float s = r.scale;
    const bool open = st.openCombo == static_cast<int>(id);
    r.fillRound(rc, 3.0f * s, (enabled && hovered(st, rc)) || open ? col::buttonHover : col::button);
    if (open) r.frameRound(rc, 3.0f * s, col::accent);
    r.text(r.body.Get(), label, D2D1::RectF(rc.left + 8.0f * s, rc.top, rc.right - 24.0f * s, rc.bottom),
           enabled ? col::text : col::faint);
    // 右端の下向きの山形
    const float cx = rc.right - 13.0f * s;
    const float cy = (rc.top + rc.bottom) * 0.5f;
    r.line(D2D1::Point2F(cx - 4.0f * s, cy - 2.0f * s), D2D1::Point2F(cx, cy + 2.0f * s),
           enabled ? col::muted : col::faint, 1.5f);
    r.line(D2D1::Point2F(cx, cy + 2.0f * s), D2D1::Point2F(cx + 4.0f * s, cy - 2.0f * s),
           enabled ? col::muted : col::faint, 1.5f);
    if (open) st.openComboRect = rc;
    if (enabled) addHit(st, rc, HitId::Combo, static_cast<int>(id));
}

// コンボの項目と、いま選ばれている番号
inline std::vector<std::wstring> comboItems(const AppState& st, ComboId id, int& selected) {
    std::vector<std::wstring> items;
    selected = -1;
    switch (id) {
        case ComboId::Target:
            for (size_t i = 0; i < st.targets.size(); ++i) {
                items.push_back(utf8ToWide(st.targets[i].label));
                if (st.targets[i].dllPath == st.selectedPath && st.targets[i].classIndex == st.selectedClass) selected = static_cast<int>(i);
            }
            break;
        case ComboId::Rate:
            for (int i = 0; i < 3; ++i) items.push_back(rateName(i));
            selected = st.rateIndex;
            break;
        case ComboId::Wiring:
            for (int i = 0; i < 5; ++i) items.push_back(wiringName(i));
            selected = static_cast<int>(st.wiring);
            break;
        case ComboId::Display:
            for (int i = 0; i < 3; ++i) items.push_back(displayName(i));
            selected = static_cast<int>(st.display);
            break;
    }
    return items;
}

inline std::wstring comboLabel(const AppState& st, ComboId id) {
    int sel = -1;
    const auto items = comboItems(st, id, sel);
    const std::wstring value = (sel >= 0 && sel < static_cast<int>(items.size())) ? items[static_cast<size_t>(sel)]
                                                                                    : std::wstring(L"(DSP DLL なし)");
    switch (id) {
        case ComboId::Target: return value;
        case ComboId::Rate: return L"サンプルレート: " + value;
        case ComboId::Wiring: return L"入力: " + value;
        case ComboId::Display: return L"表示: " + value;
    }
    return value;
}

// コンボの開いた一覧 (いちばん上に描く)
inline void drawComboPopup(AppState& st, float W, float H) {
    if (st.openCombo < 0) return;
    Renderer& r = st.render;
    const float s = r.scale;
    int sel = -1;
    const auto id = static_cast<ComboId>(st.openCombo);
    const auto items = comboItems(st, id, sel);
    if (items.empty()) {
        st.openCombo = -1;
        return;
    }
    addHit(st, D2D1::RectF(0, 0, W, H), HitId::Dismiss);  // 外側のクリックで閉じる
    const D2D1_RECT_F anchor = st.openComboRect;
    const float itemH = 28.0f * s;
    float width = anchor.right - anchor.left;
    for (const auto& t : items) width = std::max(width, r.textWidth(r.body.Get(), t) + 28.0f * s);
    const float height = itemH * F(static_cast<int>(items.size())) + 6.0f * s;
    float x = anchor.left;
    if (x + width > W) x = std::max(0.0f, W - width);
    float y = anchor.bottom + 2.0f * s;
    if (y + height > H) y = std::max(0.0f, anchor.top - 2.0f * s - height);
    const D2D1_RECT_F box = rectWH(x, y, width, height);
    r.fillRound(box, 4.0f * s, col::strip);
    r.frameRound(box, 4.0f * s, col::border);
    for (size_t i = 0; i < items.size(); ++i) {
        const D2D1_RECT_F ir = rectWH(x + 3.0f * s, y + 3.0f * s + itemH * F(static_cast<int>(i)), width - 6.0f * s, itemH);
        const bool isSel = static_cast<int>(i) == sel;
        if (hovered(st, ir)) r.fillRound(ir, 3.0f * s, col::buttonHover);
        else if (isSel) r.fillRound(ir, 3.0f * s, col::selected);
        r.text(r.body.Get(), items[i], D2D1::RectF(ir.left + 10.0f * s, ir.top, ir.right - 6.0f * s, ir.bottom), col::text);
        addHit(st, ir, HitId::ComboItem, st.openCombo, static_cast<int>(i));
    }
}

// ---- 上部 ----

inline float drawTabs(AppState& st, float W) {
    Renderer& r = st.render;
    const float s = r.scale;
    const float h = 34.0f * s;
    r.fill(D2D1::RectF(0, 0, W, h), col::strip);
    float x = 6.0f * s;
    for (int i = 0; i < kModeCount; ++i) {
        const std::wstring name = modeName(i);
        const float w = r.textWidth(r.body.Get(), name) + 28.0f * s;
        const D2D1_RECT_F rc = rectWH(x, 0, w, h);
        const bool active = static_cast<int>(st.mode) == i;
        if (active) r.fill(rc, col::bg);
        else if (hovered(st, rc)) r.fill(rc, col::button);
        r.text(r.bodyC.Get(), name, rc, active ? col::text : col::muted);
        if (active) r.fill(rectWH(rc.left, h - 2.0f * s, w, 2.0f * s), col::accent);
        addHit(st, rc, HitId::Tab, i);
        x += w;
    }
    r.line(D2D1::Point2F(0, h - 0.5f), D2D1::Point2F(W, h - 0.5f), col::border);
    return h;
}

struct Flow {
    float x = 0, y = 0, left = 0, right = 0, rowH = 0, gap = 0;
    D2D1_RECT_F place(float w) {
        if (x + w > right && x > left) {
            x = left;
            y += rowH + gap;
        }
        const D2D1_RECT_F rc = rectWH(x, y, w, rowH);
        x += w + gap;
        return rc;
    }
    float bottom() const { return y + rowH; }
    void newRow() {
        if (x > left) {
            x = left;
            y += rowH + gap;
        }
    }
};

inline float comboWidth(AppState& st, ComboId id) {
    Renderer& r = st.render;
    const float s = r.scale;
    int sel = -1;
    const auto items = comboItems(st, id, sel);
    float w = r.textWidth(r.body.Get(), comboLabel(st, id));
    for (const auto& t : items) {
        std::wstring label;
        switch (id) {
            case ComboId::Target: label = t; break;
            case ComboId::Rate: label = L"サンプルレート: " + t; break;
            case ComboId::Wiring: label = L"入力: " + t; break;
            case ComboId::Display: label = L"表示: " + t; break;
        }
        w = std::max(w, r.textWidth(r.body.Get(), label));
    }
    return w + 38.0f * s;
}

// ---- 上部のスライダー ----

struct TopSliderDef {
    const wchar_t* label;
    double lo, hi;
    bool logScale;
    bool integer;
};
inline const TopSliderDef& topDef(int i) {
    static const TopSliderDef defs[kTopSliderCount] = {
        {L"周波数", 20.0, 20000.0, true, false},   // 高調波
        {L"レベル", -80.0, 0.0, false, false},     // 高調波
        {L"レベル", -80.0, 0.0, false, false},     // IMD
        {L"周波数", 20.0, 20000.0, true, false},   // オシロスコープ
        {L"レベル", -80.0, 0.0, false, false},     // オシロスコープ
        {L"周期数", 1.0, 20.0, false, true},       // オシロスコープ
        {L"レベル", -80.0, 0.0, false, false},     // Hammerstein
    };
    return defs[i];
}

inline double topToT(int i, double v) {
    const auto& d = topDef(i);
    v = std::clamp(v, d.lo, d.hi);
    if (d.logScale) return (std::log(v) - std::log(d.lo)) / (std::log(d.hi) - std::log(d.lo));
    return (v - d.lo) / (d.hi - d.lo);
}

inline double tToTop(int i, double t) {
    const auto& d = topDef(i);
    t = std::clamp(t, 0.0, 1.0);
    double v = d.logScale ? std::exp(std::log(d.lo) + t * (std::log(d.hi) - std::log(d.lo))) : d.lo + t * (d.hi - d.lo);
    if (d.integer) v = std::round(v);
    return v;
}

inline std::wstring formatTop(int i, double v) {
    switch (i) {
        case TsHarmFreq:
        case TsScopeFreq: return v >= 1000.0 ? wfmt(L"%.2f kHz", v / 1000.0) : wfmt(L"%.1f Hz", v);
        case TsScopeCycles: return wfmt(L"%d 周期", static_cast<int>(std::lround(v)));
        default: return wfmt(L"%.1f dBFS", v);
    }
}

// 値の欄は、いちばん長い表記 ("-120.0 dBFS") が入る幅を、字の幅から決める
inline float topValueWidth(Renderer& r) { return r.textWidth(r.mono.Get(), L"-120.0 dBFS") + 6.0f * r.scale; }
inline float topSliderWidth(Renderer& r) { return 44.0f * r.scale + 120.0f * r.scale + topValueWidth(r); }

inline void drawTopSlider(AppState& st, const D2D1_RECT_F& rc, int idx) {
    Renderer& r = st.render;
    const float s = r.scale;
    const double value = st.topValue[idx];
    const float labelW = 40.0f * s;
    const float valueW = topValueWidth(r);
    r.text(r.body.Get(), topDef(idx).label, D2D1::RectF(rc.left, rc.top, rc.left + labelW, rc.bottom), col::muted);
    r.text(r.mono.Get(), formatTop(idx, value), D2D1::RectF(rc.right - valueW, rc.top, rc.right, rc.bottom), col::text);
    const float trackL = rc.left + labelW + 4.0f * s;
    const float trackR = rc.right - valueW - 12.0f * s;  // つまみ (半径 7) が値の文字に触れないように
    const float cy = (rc.top + rc.bottom) * 0.5f;
    const double t = topToT(idx, value);
    const float kx = trackL + F(t) * (trackR - trackL);
    const bool dragging = st.dragTop == idx;
    const D2D1_RECT_F hit = D2D1::RectF(trackL - 8.0f * s, rc.top, trackR + 8.0f * s, rc.bottom);
    r.fillRound(D2D1::RectF(trackL, cy - 2.0f * s, trackR, cy + 2.0f * s), 2.0f * s, col::button);
    r.fillRound(D2D1::RectF(trackL, cy - 2.0f * s, kx, cy + 2.0f * s), 2.0f * s, col::accent);
    r.circle(D2D1::Point2F(kx, cy), 7.0f * s, dragging || hovered(st, hit) ? col::text : col::muted);
    r.circle(D2D1::Point2F(kx, cy), 7.0f * s - 2.5f, col::bgDeep);
    Hit h;
    h.rect = D2D1::RectF(std::floor(trackL), rc.top, std::ceil(trackR), rc.bottom);  // 値の計算に使うので、つまみの端は含めない
    h.id = HitId::TopSlider;
    h.a = idx;
    st.hits.push_back(h);
}


// つながった 1 つの部品 (選択肢のうち 1 つが選ばれる)
inline void drawSegmented(AppState& st, const D2D1_RECT_F& g, const std::vector<std::wstring>& names, int selected, HitId id,
                          float padPerItem = 22.0f, int baseIndex = 0) {
    Renderer& r = st.render;
    const float s = r.scale;
    r.fillRound(g, 3.0f * s, col::button);
    float x = g.left;
    for (size_t i = 0; i < names.size(); ++i) {
        const float w = r.textWidth(r.sm.Get(), names[i]) + padPerItem * s;
        const D2D1_RECT_F seg = rectWH(x, g.top, w, g.bottom - g.top);
        const D2D1_RECT_F inner = D2D1::RectF(seg.left + 2.0f * s, seg.top + 2.0f * s, seg.right - 2.0f * s, seg.bottom - 2.0f * s);
        const int val = baseIndex + static_cast<int>(i);
        const bool active = selected == val;
        if (active) r.fillRound(inner, 3.0f * s, col::selected);
        else if (hovered(st, seg)) r.fillRound(inner, 3.0f * s, col::buttonHover);
        r.text(r.smC.Get(), names[i], seg, active ? col::text : col::muted);
        addHit(st, seg, id, val);
        x += w;
    }
}

inline float segmentedWidth(Renderer& r, const std::vector<std::wstring>& names, float padPerItem = 22.0f) {
    float w = 0;
    for (const auto& n : names) w += r.textWidth(r.sm.Get(), n) + padPerItem * r.scale;
    return w;
}

inline float drawToolbar(AppState& st, float W, float top) {
    Renderer& r = st.render;
    const float s = r.scale;
    Flow f;
    f.left = 10.0f * s;
    f.right = W - 10.0f * s;
    f.x = f.left;
    f.y = top + 8.0f * s;
    f.rowH = 28.0f * s;
    f.gap = 8.0f * s;

    const bool linear = st.mode == Mode::Linear;
    const bool measuring =
        st.mode == Mode::Harmonic || st.mode == Mode::Imd || st.mode == Mode::Hammerstein || st.mode == Mode::Scope || st.mode == Mode::Dynamics;
    const bool hasRow2 =
        st.mode == Mode::Harmonic || st.mode == Mode::Imd || st.mode == Mode::Hammerstein || st.mode == Mode::Scope;
    const bool stereoIn = st.inCh >= 2;
    const bool stereoOut = st.outCh >= 2;

    drawCombo(st, f.place(std::min(comboWidth(st, ComboId::Target), 260.0f * s)), ComboId::Target,
              comboLabel(st, ComboId::Target), !st.targets.empty());
    if (st.mode != Mode::Startup) {
        drawCombo(st, f.place(comboWidth(st, ComboId::Rate)), ComboId::Rate, comboLabel(st, ComboId::Rate), true);
    }
    if ((linear || measuring) && stereoIn)
        drawCombo(st, f.place(comboWidth(st, ComboId::Wiring)), ComboId::Wiring, comboLabel(st, ComboId::Wiring), true);
    if (linear && stereoOut)
        drawCombo(st, f.place(comboWidth(st, ComboId::Display)), ComboId::Display, comboLabel(st, ComboId::Display), true);

    if (linear) {
        // グラフの切り替え (つながった 1 つの部品)
        std::vector<std::wstring> names;
        for (int i = 0; i < kGraphSetCount; ++i) names.push_back(graphSetName(i));
        drawSegmented(st, f.place(segmentedWidth(r, names)), names, static_cast<int>(st.graphSet), HitId::Graph);
    }

    auto btn = [&](const std::wstring& label, HitId id, bool enabled, bool active = false) {
        const float w = r.textWidth(r.body.Get(), label) + 24.0f * s;
        drawButton(st, f.place(w), label, id, 0, enabled, active);
    };
    if (st.mode == Mode::Startup) {
        btn(st.healthRunning ? L"チェック中…" : L"チェックを始める", HitId::HealthStart,
            !st.targets.empty() && !st.healthRunning, st.healthRunning);
    } else {
        btn(L"測り直す", HitId::Measure, true);
    }
    if (linear) {
        if (st.held) btn(L"残した結果を消す", HitId::ClearHold, true);
        else btn(L"今の結果を残す", HitId::Hold, st.linear != nullptr);
        drawCheck(st, f.place(checkWidth(st, L"前回と重ねる")), L"前回と重ねる", HitId::Overlay, st.overlay);
    }

    // モードごとの部品は 2 段目に並べる
    if (hasRow2) f.newRow();
    auto slider = [&](int idx) { drawTopSlider(st, f.place(topSliderWidth(r)), idx); };
    switch (st.mode) {
        case Mode::Harmonic:
            slider(TsHarmFreq);
            slider(TsHarmLevel);
            {
                const std::wstring label = st.sweeping ? L"掃引を止める" : L"自動で掃引する";
                drawIconLabelButton(st, f.place(iconButtonWidth(st, label)), st.sweeping ? Renderer::Icon::Stop : Renderer::Icon::Play,
                                    label, HitId::Sweep, true, st.sweeping);
            }
            break;
        case Mode::Imd: {
            const std::vector<std::wstring> names = {imdKindLabel(0), imdKindLabel(1)};
            drawSegmented(st, f.place(segmentedWidth(r, names)), names, static_cast<int>(st.imdKind), HitId::ImdKind);
            slider(TsImdLevel);
            break;
        }
        case Mode::Hammerstein: {
            slider(TsHammLevel);
            const float lblW = r.textWidth(r.body.Get(), L"次数") + 6.0f * s;
            r.text(r.body.Get(), L"次数", f.place(lblW), col::muted);
            std::vector<std::wstring> ordNames;
            for (int k = 2; k <= dsp_scope::kMaxHammersteinOrder; ++k) ordNames.push_back(wfmt(L"%d", k));
            drawSegmented(st, f.place(segmentedWidth(r, ordNames, 14.0f)), ordNames, st.hammersteinOrder, HitId::HammOrder, 14.0f, 2);
            if (stereoOut) {
                const std::vector<std::wstring> chNames = {L"L", L"R"};
                drawSegmented(st, f.place(segmentedWidth(r, chNames, 18.0f)), chNames, st.hammersteinCh, HitId::HammCh, 18.0f);
            }
            break;
        }
        case Mode::Scope: {
            std::vector<std::wstring> names;
            for (int i = 0; i < 4; ++i) names.push_back(waveformName(i));
            const float pad = W < 960.0f * s ? 14.0f : 22.0f;
            const float segW = segmentedWidth(r, names, pad);
            drawSegmented(st, f.place(segW), names, static_cast<int>(st.waveform), HitId::Wave, pad);
            // 小さいウィンドウでも「周期数」が 3 段目に回らないよう、幅を詰めて 2 段目に収める
            const float avail = f.right - f.left - segW - 3.0f * f.gap;
            const float sw = std::clamp(avail / 3.0f, 155.0f * s, topSliderWidth(r));
            drawTopSlider(st, f.place(sw), TsScopeFreq);
            drawTopSlider(st, f.place(sw), TsScopeLevel);
            drawTopSlider(st, f.place(sw), TsScopeCycles);
            break;
        }
        default: break;
    }
    return f.bottom() + 8.0f * s;
}

// ---- 右のパラメーターの欄 ----

// 画面に出す値: 動かした値があればそれ、なければ最後の測定のときの値
inline double paramShown(const AppState& st, size_t i) {
    const auto& p = st.params[i];
    if (const auto it = st.paramValues.find(p.id); it != st.paramValues.end()) return it->second;
    if (i < st.paramActual.size()) return st.paramActual[i];
    return p.defaultValue;
}

inline bool useLogScale(const dsp_scope::ParamInfo& p) { return p.minValue > 0.0 && p.maxValue / p.minValue >= 100.0; }

inline double paramToT(const dsp_scope::ParamInfo& p, double v) {
    v = std::clamp(v, p.minValue, p.maxValue);
    if (useLogScale(p)) return (std::log(v) - std::log(p.minValue)) / (std::log(p.maxValue) - std::log(p.minValue));
    return (v - p.minValue) / (p.maxValue - p.minValue);
}

inline double tToParam(const dsp_scope::ParamInfo& p, double t) {
    t = std::clamp(t, 0.0, 1.0);
    if (useLogScale(p)) return std::exp(std::log(p.minValue) + t * (std::log(p.maxValue) - std::log(p.minValue)));
    return p.minValue + t * (p.maxValue - p.minValue);
}

// 画面に出す値の文字列。VST3 は、測ったときの値と同じならプラグインの表記 (単位つき)、動かしている途中は 0〜1 の値を割合で出す
inline std::wstring paramText(const AppState& st, size_t i, double v);

inline std::wstring formatParam(const dsp_scope::ParamInfo& p, double v) {
    const double span = p.maxValue - p.minValue;
    const wchar_t* f = span >= 200.0 ? L"%.0f" : (span >= 20.0 ? L"%.1f" : L"%.2f");
    std::wstring s = wfmt(f, v);
    if (!p.unit.empty()) s += L" " + utf8ToWide(p.unit);
    return s;
}

inline std::wstring paramText(const AppState& st, size_t i, double v) {
    const auto& p = st.params[i];
    if (st.abi == 3) {
        if (i < st.paramActual.size() && i < st.paramDisplay.size() && !st.paramDisplay[i].empty() && std::abs(st.paramActual[i] - v) < 1e-9) {
            std::wstring s = utf8ToWide(st.paramDisplay[i]);
            if (!p.unit.empty()) s += L" " + utf8ToWide(p.unit);
            return s;
        }
        return wfmt(L"%.0f %%", v * 100.0);
    }
    return formatParam(p, v);
}

inline void drawParams(AppState& st, const D2D1_RECT_F& pane) {
    Renderer& r = st.render;
    const float s = r.scale;
    r.fill(pane, col::strip);
    r.line(D2D1::Point2F(pane.left + 0.5f, pane.top), D2D1::Point2F(pane.left + 0.5f, pane.bottom), col::border);
    addHit(st, pane, HitId::ParamArea);

    const float pad = 14.0f * s;
    const float headH = 30.0f * s;
    r.text(r.bodyBold.Get(), L"パラメーター", D2D1::RectF(pane.left + pad, pane.top + 2.0f * s, pane.right - pad, pane.top + headH), col::text);

    // 下の固定部分: 情報 2 行と「既定値に戻す」
    const float infoH = 22.0f * s;
    const float btnH = 28.0f * s;
    const bool vst3 = st.abi == 3;
    const float bottomH = infoH + btnH * (vst3 ? 2.0f : 1.0f) + (vst3 ? 22.0f : 16.0f) * s;
    const float viewTop = pane.top + headH;
    const float viewBottom = pane.bottom - bottomH;
    const D2D1_RECT_F view = D2D1::RectF(pane.left, viewTop, pane.right, viewBottom);

    const float rowH = 48.0f * s;
    st.paramViewH = viewBottom - viewTop;
    st.paramContentH = rowH * F(static_cast<int>(st.params.size()));
    const float maxScroll = std::max(0.0f, st.paramContentH - st.paramViewH);
    st.paramScroll = std::clamp(st.paramScroll, 0.0f, maxScroll);

    r.rt->PushAxisAlignedClip(view, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    if (st.params.empty()) {
        const std::wstring msg = st.abi == 3   ? L"この VST3 にはパラメーターがありません。"
                                 : st.abi == 2 ? L"この DLL にはパラメーターがありません。"
                                               : L"この DLL は ABI 1 のため、パラメーターはありません。";
        r.text(r.guide.Get(), msg, D2D1::RectF(pane.left + pad, viewTop + 4.0f * s, pane.right - pad, viewBottom), col::muted);
    }
    for (size_t i = 0; i < st.params.size(); ++i) {
        const auto& p = st.params[i];
        const float y0 = viewTop + rowH * F(static_cast<int>(i)) - st.paramScroll;
        if (y0 + rowH < viewTop || y0 > viewBottom) continue;
        const double value = paramShown(st, i);
        const std::wstring valueText = paramText(st, i, value);
        const float valueW = r.textWidth(r.mono.Get(), valueText) + 4.0f * s;
        r.text(r.body.Get(), utf8ToWide(p.name), D2D1::RectF(pane.left + pad, y0 + 4.0f * s, pane.right - pad - valueW, y0 + 26.0f * s), col::text);
        r.text(r.mono.Get(), valueText, D2D1::RectF(pane.right - pad - valueW - 4.0f * s, y0 + 4.0f * s, pane.right - pad, y0 + 26.0f * s), col::muted);
        const float trackL = pane.left + pad + 6.0f * s;
        const float trackR = pane.right - pad - 6.0f * s;
        const float cy = y0 + 34.0f * s;
        const double t = paramToT(p, value);
        const float kx = trackL + F(t) * (trackR - trackL);
        const bool dragging = st.dragParam == static_cast<int>(i);
        const D2D1_RECT_F hit = D2D1::RectF(trackL - 8.0f * s, cy - 11.0f * s, trackR + 8.0f * s, cy + 11.0f * s);
        r.fillRound(D2D1::RectF(trackL, cy - 2.0f * s, trackR, cy + 2.0f * s), 2.0f * s, col::button);
        r.fillRound(D2D1::RectF(trackL, cy - 2.0f * s, kx, cy + 2.0f * s), 2.0f * s, col::accent);
        r.circle(D2D1::Point2F(kx, cy), 7.0f * s, dragging || hovered(st, hit) ? col::text : col::muted);
        r.circle(D2D1::Point2F(kx, cy), 7.0f * s - 2.5f, col::bgDeep);
        const D2D1_RECT_F clipped = D2D1::RectF(hit.left, std::max(hit.top, viewTop), hit.right, std::min(hit.bottom, viewBottom));
        if (clipped.bottom > clipped.top) {
            Hit h;
            h.rect = D2D1::RectF(trackL, clipped.top, trackR, clipped.bottom);  // 値の計算に使うので、つまみの端は含めない
            h.id = HitId::Slider;
            h.a = static_cast<int>(i);
            st.hits.push_back(h);
        }
    }
    // はみ出すときはスクロールバーを出す (ホイールで動かせることが見て分かるように)
    if (maxScroll > 0.0f) {
        const float trackH = viewBottom - viewTop - 8.0f * s;
        const float thumbH = std::max(24.0f * s, trackH * st.paramViewH / st.paramContentH);
        const float ty = viewTop + 4.0f * s + (trackH - thumbH) * (st.paramScroll / maxScroll);
        r.fillRound(rectWH(pane.right - 6.0f * s, ty, 3.0f * s, thumbH), 1.5f * s, col::muted);
    }
    r.rt->PopAxisAlignedClip();

    // 下の固定部分
    const float by = viewBottom + 6.0f * s;
    r.line(D2D1::Point2F(pane.left + pad, viewBottom + 0.5f), D2D1::Point2F(pane.right - pad, viewBottom + 0.5f), col::border);
    drawButton(st, D2D1::RectF(pane.left + pad, by, pane.right - pad, by + btnH), L"既定値に戻す", HitId::ParamsDefault, 0,
               !st.params.empty(), false);
    float iy = by + btnH + 4.0f * s;
    if (vst3) {
        const float by2 = iy;
        drawButton(st, D2D1::RectF(pane.left + pad, by2, pane.right - pad, by2 + btnH),
                   st.editorOpen ? L"プラグインの画面を前に出す" : L"プラグインの画面を開く", HitId::OpenEditor, 0, !st.selectedPath.empty(), st.editorOpen);
        iy = by2 + btnH + 4.0f * s;
    }
    std::wstring l1;
    if (st.linear) {
        l1 = st.abi == 3 ? wfmt(L"VST3 ・ 入力 %d / 出力 %d ・ 遅延 %d", st.inCh, st.outCh, st.latency)
                         : wfmt(L"ABI %d ・ 入力 %d / 出力 %d ・ 遅延 %d", st.abi, st.inCh, st.outCh, st.latency);
    }
    r.text(r.sm.Get(), l1, D2D1::RectF(pane.left + pad, iy, pane.right - pad, iy + infoH), col::muted);
}

// ---- グラフ ----

struct Series {
    std::wstring label;
    uint32_t color = col::left;
    bool dashed = false;
    const dsp_scope::Curve* c = nullptr;
    const dsp_scope::LinearView* v = nullptr;
};

inline std::vector<Series> buildSeries(const dsp_scope::LinearView& v, Display d) {
    std::vector<Series> out;
    if (!v.ok) return out;
    auto add = [&](std::wstring label, uint32_t color, bool dashed, const dsp_scope::Curve& c) {
        if (!c.valid()) return;
        Series se;
        se.label = std::move(label);
        se.color = color;
        se.dashed = dashed;
        se.c = &c;
        se.v = &v;
        out.push_back(std::move(se));
    };
    if (v.outCh < 2) {
        if (d == Display::Matrix && v.inCh == 2) {
            add(L"L→出力", col::left, false, v.h[0][0]);
            add(L"R→出力", col::right, false, v.h[0][1]);
        } else {
            add(L"出力", col::left, false, v.out[0]);
        }
        return out;
    }
    switch (d) {
        case Display::LeftRight:
            add(L"L", col::left, false, v.out[0]);
            add(L"R", col::right, false, v.out[1]);
            break;
        case Display::MidSide:
            add(L"Mid", col::mid, false, v.mid);
            add(L"Side", col::side, false, v.side);
            break;
        case Display::Matrix:
            if (v.inCh < 2) {
                add(L"→ L", col::left, false, v.h[0][0]);
                add(L"→ R", col::right, false, v.h[1][0]);
            } else {
                add(L"L→L", col::left, false, v.h[0][0]);
                add(L"R→R", col::right, false, v.h[1][1]);
                add(L"L→R", col::right, true, v.h[1][0]);
                add(L"R→L", col::left, true, v.h[0][1]);
            }
            break;
    }
    return out;
}

struct Range {
    double lo = 0.0;
    double hi = 1.0;
};

inline double niceStep(double raw) {
    if (!(raw > 0.0) || !std::isfinite(raw)) return 1.0;
    const double mag = std::pow(10.0, std::floor(std::log10(raw)));
    const double n = raw / mag;
    const double k = n <= 1.0 ? 1.0 : (n <= 2.0 ? 2.0 : (n <= 5.0 ? 5.0 : 10.0));
    return k * mag;
}

inline std::vector<double> niceTicks(double lo, double hi, int maxCount, double& step) {
    std::vector<double> t;
    step = niceStep((hi - lo) / static_cast<double>(std::max(1, maxCount)));
    for (double v = std::ceil(lo / step - 1e-9) * step; v <= hi + step * 1e-6 && t.size() < 200; v += step) t.push_back(v);
    return t;
}

inline std::wstring tickText(double v, double step) {
    if (std::abs(v) < step * 1e-6) v = 0.0;
    const int dec = step >= 1.0 ? 0 : std::min(4, static_cast<int>(std::ceil(-std::log10(step) - 1e-9)));
    return wfmt(L"%.*f", dec, v);
}

inline void freqIndexRange(const dsp_scope::LinearView& v, size_t& k0, size_t& k1) {
    k0 = 1;
    k1 = v.freqHz.size();
    if (v.freqHz.size() < 3) return;
    const double df = v.freqHz[1] - v.freqHz[0];
    k0 = std::max<size_t>(1, static_cast<size_t>(std::ceil(kFreqMin / df)));
    k1 = std::min(v.freqHz.size(), static_cast<size_t>(std::floor(kFreqMax / df)) + 1);
}

inline double irTimeMax(const std::vector<const Series*>& all) {
    double peak = 0.0;
    for (const auto* se : all)
        for (double x : se->c->ir) peak = std::max(peak, std::abs(x));
    double t = 1.0;
    for (const auto* se : all) {
        const auto& ir = se->c->ir;
        size_t last = 0;
        for (size_t i = ir.size(); i-- > 0;) {
            if (std::abs(ir[i]) > peak * 1e-3) {
                last = i;
                break;
            }
        }
        t = std::max(t, static_cast<double>(last + 1) / se->v->sampleRate * 1000.0 * 1.15);
    }
    return std::min(niceStep(t), 500.0);
}

inline Range autoRange(PaneKind kind, const std::vector<const Series*>& all) {
    if (kind == PaneKind::Phase) return {-180.0, 180.0};
    double mn = 1e300;
    double mx = -1e300;
    for (const auto* se : all) {
        if (kind == PaneKind::Ir) {
            for (double x : se->c->ir) {
                mn = std::min(mn, x);
                mx = std::max(mx, x);
            }
            continue;
        }
        size_t k0 = 1, k1 = 0;
        freqIndexRange(*se->v, k0, k1);
        const auto& vals = kind == PaneKind::Mag ? se->c->magDb : se->c->groupDelayMs;
        for (size_t k = k0; k < k1 && k < vals.size(); ++k) {
            if (!std::isfinite(vals[k])) continue;
            mn = std::min(mn, vals[k]);
            mx = std::max(mx, vals[k]);
        }
    }
    if (mn > mx) return kind == PaneKind::Mag ? Range{-48.0, 12.0} : Range{0.0, 1.0};
    if (kind == PaneKind::Ir) {
        const double m = std::max(std::max(std::abs(mn), std::abs(mx)) * 1.1, 1e-3);
        return {-m, m};
    }
    if (kind == PaneKind::Mag) {
        double span = std::max(mx - mn, 6.0);
        const double step = niceStep(span / 5.0);
        double hi = std::ceil((mx + 0.02 * span) / step) * step;
        double lo = std::floor((mn - 0.02 * span) / step) * step;
        lo = std::max(lo, hi - 120.0);
        if (hi - lo < 3.0 * step) lo = hi - 3.0 * step;
        return {lo, hi};
    }
    // 群遅延: 0 を含め、細かすぎる幅にはしない
    mn = std::min(mn, 0.0);
    mx = std::max(mx, 0.0);
    double span = std::max(mx - mn, 0.1);
    const double step = niceStep(span / 5.0);
    double hi = std::ceil((mx + 0.05 * span) / step) * step;
    double lo = (mn < 0.0) ? std::floor((mn - 0.05 * span) / step) * step : 0.0;
    if (hi - lo < 2.0 * step) hi = lo + 2.0 * step;
    return {lo, hi};
}

struct PaneXf {
    D2D1_RECT_F r{};
    bool freq = true;
    double tMax = 1.0;
    double lo = 0.0;
    double hi = 1.0;
    float x(double v) const {
        const double w = static_cast<double>(r.right - r.left);
        if (freq) {
            const double c = std::clamp(v, kFreqMin, kFreqMax);
            return r.left + F((std::log10(c) - std::log10(kFreqMin)) / (std::log10(kFreqMax) - std::log10(kFreqMin)) * w);
        }
        return r.left + F(v / tMax * w);
    }
    float y(double v) const {
        const double h = static_cast<double>(r.bottom - r.top);
        const double t = (hi - v) / (hi - lo);
        return r.top + F(std::clamp(t, -50.0, 51.0) * h);
    }
    double xInv(float px) const {
        const double t = static_cast<double>(px - r.left) / static_cast<double>(r.right - r.left);
        if (freq) return std::pow(10.0, std::log10(kFreqMin) + t * (std::log10(kFreqMax) - std::log10(kFreqMin)));
        return t * tMax;
    }
};

inline void drawCurve(Renderer& r, const PaneXf& xf, PaneKind kind, const Series& se, float alpha, float width) {
    const auto& c = *se.c;
    const auto& v = *se.v;
    Segments segs;
    std::vector<D2D1_POINT_2F> cur;
    auto flush = [&] {
        if (cur.size() >= 2) segs.push_back(cur);
        cur.clear();
    };
    if (kind == PaneKind::Ir) {
        const size_t n = std::min(c.ir.size(), static_cast<size_t>(xf.tMax * 1e-3 * v.sampleRate) + 2);
        for (size_t i = 0; i < n; ++i)
            cur.push_back(D2D1::Point2F(xf.x(static_cast<double>(i) / v.sampleRate * 1000.0), xf.y(c.ir[i])));
        flush();
    } else {
        const auto& vals = kind == PaneKind::Mag ? c.magDb : (kind == PaneKind::Phase ? c.phaseDeg : c.groupDelayMs);
        double prev = 0.0;
        float lastX = -1e9f;
        for (size_t k = 1; k < v.freqHz.size() && k < vals.size(); ++k) {
            const double f = v.freqHz[k];
            if (f < kFreqMin * 0.9) continue;
            if (f > kFreqMax * 1.1) break;
            const double val = vals[k];
            if (!std::isfinite(val)) {
                flush();
                continue;
            }
            if (kind == PaneKind::Phase && !cur.empty() && std::abs(val - prev) > 180.0) flush();  // 折り返しでは線を切る
            const float px = xf.x(f);
            if (!cur.empty() && px - lastX < 0.6f) continue;
            cur.push_back(D2D1::Point2F(px, xf.y(val)));
            lastX = px;
            prev = val;
        }
        flush();
    }
    r.path(segs, se.color, width, alpha, se.dashed);
}

inline void drawSmallButton(AppState& st, const D2D1_RECT_F& rc, const std::wstring& label, HitId id, int paneIdx, bool active) {
    drawButton(st, rc, label, id, paneIdx, true, active, true);
}

struct LegendItem {
    std::wstring label;
    uint32_t color = col::left;
    bool dashed = false;
};

inline void drawLegendItems(AppState& st, const D2D1_RECT_F& plot, const std::vector<LegendItem>& cur, bool hasRef,
                            const std::wstring& refText, float topOffset = 0.0f, bool horizontal = false,
                            bool atBottom = false) {
    Renderer& r = st.render;
    const float s = r.scale;
    const float rowH = 20.0f * s;
    float w = 0;
    float h = 0;
    if (horizontal) {  // 1 行に並べる (低いグラフで、データを隠さないように)
        for (const auto& se : cur) w += r.textWidth(r.sm.Get(), se.label) + 44.0f * s;
        w += 4.0f * s;
        h = rowH + 6.0f * s;
    } else {
        for (const auto& se : cur) w = std::max(w, r.textWidth(r.sm.Get(), se.label));
        w += 44.0f * s;
        if (hasRef) w = std::max(w, r.textWidth(r.sm.Get(), refText) + 16.0f * s);
        h = rowH * F(static_cast<int>(cur.size()) + (hasRef ? 1 : 0)) + 8.0f * s;
    }
    const float top = atBottom ? plot.bottom - h - 6.0f * s : plot.top + 8.0f * s + topOffset;
    const D2D1_RECT_F box = rectWH(plot.right - w - 8.0f * s, top, w, h);
    if (box.left < plot.left + 4.0f * s) return;
    r.rt->PushAxisAlignedClip(plot, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);  // 低いグラフでも、外にはみ出さない
    r.fill(box, col::bg, 0.88f);
    r.frame(box, col::border);
    if (horizontal) {
        float x = box.left + 6.0f * s;
        const float cy = box.top + h * 0.5f;
        for (const auto& se : cur) {
            r.line(D2D1::Point2F(x, cy), D2D1::Point2F(x + 20.0f * s, cy), se.color, 2.2f, 1.0f, se.dashed);
            const float tw = r.textWidth(r.sm.Get(), se.label);
            r.text(r.sm.Get(), se.label, D2D1::RectF(x + 26.0f * s, box.top, x + 26.0f * s + tw + 4.0f * s, box.bottom), col::text);
            x += tw + 44.0f * s;
        }
    } else {
        float y = box.top + 4.0f * s;
        for (const auto& se : cur) {
            const float cy = y + rowH * 0.5f;
            r.line(D2D1::Point2F(box.left + 8.0f * s, cy), D2D1::Point2F(box.left + 30.0f * s, cy), se.color, 2.2f, 1.0f, se.dashed);
            r.text(r.sm.Get(), se.label, D2D1::RectF(box.left + 36.0f * s, y, box.right - 4.0f * s, y + rowH), col::text);
            y += rowH;
        }
        if (hasRef) r.text(r.sm.Get(), refText, D2D1::RectF(box.left + 8.0f * s, y, box.right - 4.0f * s, y + rowH), col::muted);
    }
    r.rt->PopAxisAlignedClip();
}

inline void drawLegend(AppState& st, const D2D1_RECT_F& plot, const std::vector<Series>& cur, bool hasRef,
                       const std::wstring& refText) {
    std::vector<LegendItem> items;
    for (const auto& se : cur) items.push_back({se.label, se.color, se.dashed});
    drawLegendItems(st, plot, items, hasRef, refText);
}

inline const wchar_t* paneTitle(PaneKind k) {
    switch (k) {
        case PaneKind::Mag: return L"振幅 (dB)";
        case PaneKind::Phase: return L"位相 (度)";
        case PaneKind::Ir: return L"インパルス応答 (横軸 ms)";
        case PaneKind::GroupDelay: return L"群遅延 (ms)";
        case PaneKind::Spectrum: return L"出力のスペクトル (dBFS)";
        case PaneKind::Wave: return L"波形";
        case PaneKind::Hammerstein: return L"Hammerstein";
        case PaneKind::DynStatic: return L"入出力の静特性 (dBFS)";
        case PaneKind::DynTime: return L"時間の応答 (包絡)";
    }
    return L"";
}

// 見出しと範囲の部品 (自動、－、＋、▲、▼)。狭いグラフでは部品を小さくし、見出しは部品の手前で切る (重ならないように)
inline void drawPaneHeader(AppState& st, const D2D1_RECT_F& O, const D2D1_RECT_F& P, int ki, const std::wstring& title, bool buttons) {
    Renderer& r = st.render;
    const float s = r.scale;
    const float headerH = 28.0f * s;
    AxisState& ax = st.axes[ki];
    const float paneW = P.right - P.left;
    const bool narrow = paneW < 420.0f * s;
    const float bh = (narrow ? 20.0f : 22.0f) * s;
    const float by = O.top + (headerH - bh) * 0.5f;
    float x = P.right;
    if (buttons) {
        const float wBtn = (narrow ? 22.0f : 26.0f) * s;
        const float wAuto = (narrow ? 38.0f : 42.0f) * s;
        const float gap = 3.0f * s;
        // 見出しが入らないときは、上下に動かすボタン (▲▼) を省く。範囲は「自動」と「－」「＋」で変えられる
        const float allW = wBtn * 4.0f + wAuto + gap * 4.0f;
        const bool shift = r.textWidth(r.body.Get(), title) + 16.0f * s + allW <= (P.right - O.left);
        if (shift) {
            x -= wBtn;
            drawPaneIconButton(st, rectWH(x, by, wBtn, bh), Renderer::Icon::Down, HitId::PaneDown, ki);
            x -= wBtn + gap;
            drawPaneIconButton(st, rectWH(x, by, wBtn, bh), Renderer::Icon::Up, HitId::PaneUp, ki);
            x -= gap;
        }
        x -= wBtn;
        drawPaneIconButton(st, rectWH(x, by, wBtn, bh), Renderer::Icon::Plus, HitId::PaneZoomIn, ki);
        x -= wBtn + gap;
        drawPaneIconButton(st, rectWH(x, by, wBtn, bh), Renderer::Icon::Minus, HitId::PaneZoomOut, ki);
        x -= wAuto + gap;
        drawSmallButton(st, rectWH(x, by, wAuto, bh), L"自動", HitId::PaneAuto, ki, ax.autoRange);
    }
    const D2D1_RECT_F titleRc = D2D1::RectF(O.left + 8.0f * s, O.top, x - 8.0f * s, O.top + headerH);
    if (titleRc.right - titleRc.left > 24.0f * s) {
        r.rt->PushAxisAlignedClip(titleRc, D2D1_ANTIALIAS_MODE_ALIASED);
        r.text(r.body.Get(), title, D2D1::RectF(titleRc.left, titleRc.top, titleRc.left + 400.0f * s, titleRc.bottom), col::text);
        r.rt->PopAxisAlignedClip();
    }
}

inline void drawPane(AppState& st, PaneKind kind, const D2D1_RECT_F& O, bool withLegend, const std::vector<Series>& cur,
                     const std::vector<Series>& ref, const std::wstring& refText) {
    Renderer& r = st.render;
    const float s = r.scale;
    const float headerH = 28.0f * s;
    // 右端の目盛り (20k) が切れないよう、右は文字の半分より広く空ける
    const D2D1_RECT_F P = D2D1::RectF(O.left + 58.0f * s, O.top + headerH, O.right - 30.0f * s, O.bottom - 22.0f * s);
    if (P.right - P.left < 60.0f * s || P.bottom - P.top < 24.0f * s) return;
    const int ki = static_cast<int>(kind);
    AxisState& ax = st.axes[ki];

    std::vector<const Series*> all;
    for (const auto& se : cur) all.push_back(&se);
    for (const auto& se : ref) all.push_back(&se);

    PaneXf xf;
    xf.r = P;
    xf.freq = kind != PaneKind::Ir;
    xf.tMax = kind == PaneKind::Ir ? irTimeMax(all) : 1.0;
    Range rg = autoRange(kind, all);
    if (!ax.autoRange) rg = {ax.lo, ax.hi};
    ax.curLo = rg.lo;
    ax.curHi = rg.hi;
    xf.lo = rg.lo;
    xf.hi = rg.hi;

    PaneRect pr;
    pr.kind = kind;
    pr.plot = P;
    pr.yLo = rg.lo;
    pr.yHi = rg.hi;
    pr.tMax = xf.tMax;
    const int paneIdx = static_cast<int>(st.panes.size());
    st.panes.push_back(pr);
    addHit(st, P, HitId::Plot, paneIdx);

    drawPaneHeader(st, O, P, ki, paneTitle(kind), true);

    r.fill(P, col::bgDeep);

    // 横軸の目盛り
    if (kind != PaneKind::Ir) {
        struct Tick { double hz; const wchar_t* label; };
        static constexpr Tick ticks[] = {{20, L"20"},   {50, L"50"},   {100, L"100"},  {200, L"200"},  {500, L"500"},
                                         {1000, L"1k"}, {2000, L"2k"}, {5000, L"5k"},  {10000, L"10k"}, {20000, L"20k"}};
        for (const auto& t : ticks) {
            const float x = xf.x(t.hz);
            r.line(D2D1::Point2F(x, P.top), D2D1::Point2F(x, P.bottom), col::grid);
        }
        // 文字が重なるときは、20 / 100 / 1k / 10k を先に置き、ほかはその間に入るときだけ出す
        static constexpr bool major[] = {true, false, true, false, false, true, false, false, true, false};
        const float labelGap = 6.0f * s;
        std::vector<std::pair<float, float>> used;
        for (int pass = 0; pass < 2; ++pass) {
            for (size_t i = 0; i < std::size(ticks); ++i) {
                if ((pass == 0) != major[i]) continue;
                const float x = xf.x(ticks[i].hz);
                const float half = r.textWidth(r.smC.Get(), ticks[i].label) * 0.5f;
                const bool clash = std::any_of(used.begin(), used.end(), [&](const auto& u) {
                    return x - half < u.second + labelGap && x + half > u.first - labelGap;
                });
                if (clash) continue;
                used.push_back({x - half, x + half});
                r.text(r.smC.Get(), ticks[i].label, D2D1::RectF(x - 24.0f * s, P.bottom + 2.0f * s, x + 24.0f * s, O.bottom), col::muted);
            }
        }
    } else {
        double step = 1.0;
        const auto ticks = niceTicks(0.0, xf.tMax, std::max(2, static_cast<int>((P.right - P.left) / (70.0f * s))), step);
        for (double t : ticks) {
            const float x = xf.x(t);
            r.line(D2D1::Point2F(x, P.top), D2D1::Point2F(x, P.bottom), col::grid);
            r.text(r.smC.Get(), tickText(t, step), D2D1::RectF(x - 24.0f * s, P.bottom + 2.0f * s, x + 24.0f * s, O.bottom), col::muted);
        }
    }
    // 縦軸の目盛り
    {
        double step = 1.0;
        const int maxCount = std::max(2, static_cast<int>((P.bottom - P.top) / (30.0f * s)));
        const auto ticks = kind == PaneKind::Phase ? std::vector<double>{-180, -90, 0, 90, 180} : niceTicks(rg.lo, rg.hi, maxCount, step);
        if (kind == PaneKind::Phase) step = 90.0;
        for (double t : ticks) {
            const float y = xf.y(t);
            const bool zero = std::abs(t) < step * 1e-6;
            r.line(D2D1::Point2F(P.left, y), D2D1::Point2F(P.right, y), zero ? col::zero : col::grid, zero ? 1.4f : 1.0f);
            r.text(r.smR.Get(), tickText(t, step), D2D1::RectF(O.left, y - 9.0f * s, P.left - 6.0f * s, y + 9.0f * s), col::muted);
        }
    }

    // 曲線 (薄い前回 → 今の結果の順)
    r.rt->PushAxisAlignedClip(P, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    for (const auto& se : ref) drawCurve(r, xf, kind, se, 0.38f, 1.6f);
    for (const auto& se : cur) drawCurve(r, xf, kind, se, 1.0f, 2.0f);
    // カーソルの縦線
    if (inRect(P, st.mouseX, st.mouseY) && st.dragParam < 0) {
        const float mx = F(st.mouseX);
        r.line(D2D1::Point2F(mx, P.top), D2D1::Point2F(mx, P.bottom), col::muted, 1.0f, 0.7f, true);
    }
    r.rt->PopAxisAlignedClip();
    r.frame(P, col::border);

    if (withLegend) drawLegend(st, P, cur, !ref.empty(), refText);
}

// カーソルの近くに出す値の箱 (見出し 1 行と、色つきの行)
inline void drawTipBox(AppState& st, float W, float H, const std::wstring& head, const std::vector<std::wstring>& rows,
                       const std::vector<uint32_t>& colors, const std::vector<bool>& dashes) {
    Renderer& r = st.render;
    const float s = r.scale;
    float w = r.textWidth(r.bodyBold.Get(), head);
    for (const auto& t : rows) w = std::max(w, r.textWidth(r.mono.Get(), t) + 22.0f * s);
    w += 20.0f * s;
    const float rowH = 20.0f * s;
    const float h = 28.0f * s + rowH * F(static_cast<int>(rows.size())) + 6.0f * s;
    float x = F(st.mouseX) + 16.0f * s;
    float y = F(st.mouseY) + 16.0f * s;
    if (x + w > W) x = F(st.mouseX) - 16.0f * s - w;
    if (y + h > H) y = F(st.mouseY) - 16.0f * s - h;
    x = std::max(0.0f, x);
    y = std::max(0.0f, y);
    const D2D1_RECT_F box = rectWH(x, y, w, h);
    r.fill(box, col::bgDeep, 0.96f);
    r.frame(box, col::border);
    r.text(r.bodyBold.Get(), head, D2D1::RectF(x + 10.0f * s, y + 4.0f * s, x + w, y + 26.0f * s), col::text);
    float ry = y + 28.0f * s;
    for (size_t i = 0; i < rows.size(); ++i) {
        r.line(D2D1::Point2F(x + 8.0f * s, ry + rowH * 0.5f), D2D1::Point2F(x + 20.0f * s, ry + rowH * 0.5f), colors[i], 2.2f, 1.0f, dashes[i]);
        r.text(r.mono.Get(), rows[i], D2D1::RectF(x + 26.0f * s, ry, x + w, ry + rowH), col::text);
        ry += rowH;
    }
}

// カーソルの位置での値を L と R 並べて出す
inline void drawTooltip(AppState& st, float W, float H, const std::vector<Series>& cur) {
    if (st.dragParam >= 0 || st.openCombo >= 0 || cur.empty()) return;
    const PaneRect* pane = nullptr;
    for (const auto& p : st.panes)
        if (inRect(p.plot, st.mouseX, st.mouseY)) pane = &p;
    if (!pane) return;

    PaneXf xf;
    xf.r = pane->plot;
    xf.freq = pane->kind != PaneKind::Ir;
    xf.tMax = pane->tMax;
    const double xv = xf.xInv(F(st.mouseX));

    std::wstring head;
    std::vector<std::wstring> rows;
    std::vector<uint32_t> colors;
    std::vector<bool> dashes;
    const auto& v = *cur.front().v;
    if (pane->kind == PaneKind::Ir) {
        const size_t idx = static_cast<size_t>(std::max(0.0, std::round(xv * 1e-3 * v.sampleRate)));
        head = wfmt(L"%.3f ms (%zu サンプル目)", xv, idx);
        for (const auto& se : cur) {
            const double val = idx < se.c->ir.size() ? se.c->ir[idx] : 0.0;
            rows.push_back(wfmt(L"%-6ls %+.5f", se.label.c_str(), val));
            colors.push_back(se.color);
            dashes.push_back(se.dashed);
        }
    } else {
        head = xv >= 1000.0 ? wfmt(L"%.2f kHz", xv / 1000.0) : wfmt(L"%.1f Hz", xv);
        auto num = [](const wchar_t* f, double val, const wchar_t* dash) { return std::isfinite(val) ? wfmt(f, val) : std::wstring(dash); };
        for (const auto& se : cur) {
            const double mag = dsp_scope::valueAtFreq(v.freqHz, se.c->magDb, xv);
            const double ph = dsp_scope::phaseAtFreq(v.freqHz, se.c->phaseDeg, xv);
            const double gd = dsp_scope::valueAtFreq(v.freqHz, se.c->groupDelayMs, xv);
            rows.push_back(wfmt(L"%-6ls %ls dB %ls° %ls ms", se.label.c_str(), num(L"%+7.2f", mag, L"    ---").c_str(),
                                num(L"%+7.1f", ph, L"    ---").c_str(), num(L"%+7.3f", gd, L"    ---").c_str()));
            colors.push_back(se.color);
            dashes.push_back(se.dashed);
        }
        if (st.display == Display::LeftRight && v.outCh == 2 && !v.lrPhaseDiffDeg.empty()) {
            const double dp = dsp_scope::phaseAtFreq(v.freqHz, v.lrPhaseDiffDeg, xv);
            const double dt = dsp_scope::valueAtFreq(v.freqHz, v.lrTimeDiffMs, xv);
            rows.push_back(wfmt(L"R-L    位相差 %ls°  時間差 %ls ms", num(L"%+.1f", dp, L"---").c_str(), num(L"%+.3f", dt, L"---").c_str()));
            colors.push_back(col::muted);
            dashes.push_back(false);
        }
    }

    drawTipBox(st, W, H, head, rows, colors, dashes);
}

inline void drawGuide(AppState& st, const D2D1_RECT_F& area) {
    Renderer& r = st.render;
    const float s = r.scale;
    const float pad = 24.0f * s;
    r.text(r.bodyBold.Get(), L"DSP ターゲットが見つかりません", D2D1::RectF(area.left + pad, area.top + 16.0f * s, area.right - pad, area.top + 44.0f * s), col::text);
    const std::wstring guide =
        L"自分で書いた信号処理 (DLL) をビルドすると、ここに周波数特性や位相が表示されます。\n\n"
        L"1. CMakeLists.txt に共有ライブラリを追加:\n"
        L"   add_library(my_dsp SHARED my_dsp.cpp)\n\n"
        L"2. presto_dsp.h を include して、クラスとマクロを書く:\n"
        L"   #include \"presto_dsp.h\"\n"
        L"   class MyDsp {\n"
        L"   public:\n"
        L"       MyDsp(double sr, int maxFrames, int ch);\n"
        L"       void process(const float* const* in, float* const* out, int frames);\n"
        L"   };\n"
        L"   PRESTO_DSP_EXPORT(MyDsp)\n\n"
        L"   パラメーター (kParams、setParam、getParam)、reset、latency、\n"
        L"   kInChannels / kOutChannels を足すと、右の欄に出て、ステレオも測れます。\n\n"
        L"3. presto_dsp.h の場所:\n   " +
        st.sdkHeaderPath.wstring() + L"\n\nビルドが終わったら、上の「測り直す」を押すか、そのままビルドをやり直してください。";
    r.text(r.guide.Get(), guide, D2D1::RectF(area.left + pad, area.top + 52.0f * s, area.right - pad, area.bottom - pad), col::muted);
}

inline void drawLinear(AppState& st, const D2D1_RECT_F& area) {
    Renderer& r = st.render;
    const float s = r.scale;
    if (st.targets.empty() && !st.linear && !st.measuring) {
        drawGuide(st, area);
        return;
    }
    if (!st.view.ok) {
        r.text(r.body.Get(), st.measuring ? L"測定しています…" : L"測定結果がありません", D2D1::RectF(area.left + 24.0f * s, area.top + 20.0f * s, area.right, area.top + 48.0f * s), col::muted);
        return;
    }
    const auto cur = buildSeries(st.view, st.display);
    std::vector<Series> ref;
    std::wstring refText;
    if (st.overlay) {
        if (st.held && st.refView.ok) {
            ref = buildSeries(st.refView, st.display);
            refText = L"薄い線: 残した結果";
        } else if (!st.held && st.previous && st.refView.ok) {
            ref = buildSeries(st.refView, st.display);
            refText = L"薄い線: 前回のビルド (" + utf8ToWide(st.previousTimestamp) + L")";
        }
    }

    std::vector<PaneKind> kinds;
    int cols = 1;
    std::vector<float> weights;
    switch (st.graphSet) {
        case GraphSet::MagPhase: kinds = {PaneKind::Mag, PaneKind::Phase}; weights = {0.58f, 0.42f}; break;
        case GraphSet::Mag: kinds = {PaneKind::Mag}; weights = {1.0f}; break;
        case GraphSet::Phase: kinds = {PaneKind::Phase}; weights = {1.0f}; break;
        case GraphSet::Ir: kinds = {PaneKind::Ir}; weights = {1.0f}; break;
        case GraphSet::GroupDelay: kinds = {PaneKind::GroupDelay}; weights = {1.0f}; break;
        case GraphSet::All:
            kinds = {PaneKind::Mag, PaneKind::Phase, PaneKind::Ir, PaneKind::GroupDelay};
            cols = 2;
            weights = {0.5f, 0.5f, 0.5f, 0.5f};
            break;
    }
    const float m = 8.0f * s;
    const D2D1_RECT_F A = D2D1::RectF(area.left + m, area.top + 2.0f * s, area.right - m, area.bottom - m);
    const float gap = 6.0f * s;
    if (cols == 1) {
        float totalH = (A.bottom - A.top) - gap * F(static_cast<int>(kinds.size()) - 1);
        float y = A.top;
        for (size_t i = 0; i < kinds.size(); ++i) {
            const float h = totalH * weights[i];
            drawPane(st, kinds[i], D2D1::RectF(A.left, y, A.right, y + h), i == 0, cur, ref, refText);
            y += h + gap;
        }
    } else {
        const float cw = ((A.right - A.left) - gap) * 0.5f;
        const float ch = ((A.bottom - A.top) - gap) * 0.5f;
        for (size_t i = 0; i < kinds.size(); ++i) {
            const float x = A.left + (cw + gap) * F(static_cast<int>(i % 2));
            const float y = A.top + (ch + gap) * F(static_cast<int>(i / 2));
            drawPane(st, kinds[i], rectWH(x, y, cw, ch), i == 0, cur, ref, refText);
        }
    }
    drawTooltip(st, area.right, area.bottom, cur);
}

inline void drawPlaceholder(AppState& st, const D2D1_RECT_F& area) {
    Renderer& r = st.render;
    const float s = r.scale;
    const std::wstring name = modeName(static_cast<int>(st.mode));
    r.text(r.bodyBold.Get(), L"「" + name + L"」は次の段階で作ります", D2D1::RectF(area.left + 24.0f * s, area.top + 24.0f * s, area.right - 24.0f * s, area.top + 54.0f * s), col::text);
    r.text(r.body.Get(), L"今は「線形」「高調波」「IMD」「Hammerstein」「オシロスコープ」「ダイナミクス」が使えます。パラメーターは右の欄で変えられます。",
           D2D1::RectF(area.left + 24.0f * s, area.top + 58.0f * s, area.right - 24.0f * s, area.top + 86.0f * s), col::muted);
}

inline void drawStatus(AppState& st, const D2D1_RECT_F& rc) {
    Renderer& r = st.render;
    const float s = r.scale;
    r.fill(rc, col::strip);
    r.line(D2D1::Point2F(rc.left, rc.top + 0.5f), D2D1::Point2F(rc.right, rc.top + 0.5f), col::border);
    std::wstring text;
    uint32_t color = col::muted;
    if (!st.errorText.empty()) {
        text = L"エラー: " + utf8ToWide(st.errorText);
        color = col::error;
    } else if (st.measuring) {
        text = L"測定しています…";
        color = col::accent;
    } else if (st.linear && st.linear->hasNonFinite) {
        text = wfmt(L"警告: 出力に NaN / Inf を %d 件検出しました", st.linear->nanCount);
        color = col::warn;
    } else if (st.view.ok) {
        const auto& v = st.view;
        std::wstring s1 = utf8ToWide(st.lastMeasuredFileName);
        if (!st.lastTimestamp.empty()) s1 += L" (" + utf8ToWide(st.lastTimestamp) + L")";
        const double l = dsp_scope::valueAtFreq(v.freqHz, v.out[0].magDb, 1000.0);
        if (v.outCh == 2) {
            const double rr = dsp_scope::valueAtFreq(v.freqHz, v.out[1].magDb, 1000.0);
            const double dp = dsp_scope::phaseAtFreq(v.freqHz, v.lrPhaseDiffDeg, 1000.0);
            text = s1 + wfmt(L"  ・  1 kHz: L %+.2f dB / R %+.2f dB  ・  R-L 位相差 %+.1f°", l, rr, dp);
        } else {
            text = s1 + wfmt(L"  ・  1 kHz: %+.2f dB", l);
        }
    }
    r.text(r.sm.Get(), text, D2D1::RectF(rc.left + 12.0f * s, rc.top + 1.0f, rc.right - 12.0f * s, rc.bottom), color);
}

}  // namespace scope
