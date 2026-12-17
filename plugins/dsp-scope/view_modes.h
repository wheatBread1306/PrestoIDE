// 高調波、IMD、オシロスコープの画面と、全体の描画 (paintContent)。部品は view.h のものを使い回す。
#pragma once

#include "view.h"

namespace scope {

// ---- 数値の書式 ----

// dB の値。-150 より小さいものは「測定の床より下」として "<-150"、出せないものは "---"
inline std::wstring fmtDb(double v, const wchar_t* f = nullptr) {
    if (!std::isfinite(v)) return L"---";
    if (v < -150.0) return L"<-150";
    if (f) return wfmt(f, v);
    return v < -99.95 ? wfmt(L"%.0f", v) : wfmt(L"%.1f", v);  // 表の中で 5 文字に収める
}

inline std::wstring fmtPct(double v) {
    if (!std::isfinite(v)) return L"---";
    if (v >= 100.0) return wfmt(L"%.0f", v);
    if (v >= 10.0) return wfmt(L"%.1f", v);
    if (v >= 0.1) return wfmt(L"%.3f", v);
    if (v >= 0.001) return wfmt(L"%.4f", v);
    return wfmt(L"%.1e", v);
}

// 表の中の周波数 (幅を取らない書き方)
inline std::wstring fmtFreqShort(double hz) { return hz >= 1000.0 ? wfmt(L"%.2fk", hz / 1000.0) : wfmt(L"%.0f", hz); }

inline std::wstring fmtFreq(double hz) { return hz >= 1000.0 ? wfmt(L"%.2f kHz", hz / 1000.0) : wfmt(L"%.1f Hz", hz); }

// ---- スペクトルのグラフ ----

struct SpecXf {
    D2D1_RECT_F r{};
    double fHi = 24000.0;
    double lo = -120.0;
    double hi = 0.0;
    float x(double f) const {
        const double w = static_cast<double>(r.right - r.left);
        const double c = std::clamp(f, kFreqMin, fHi);
        return r.left + F((std::log10(c) - std::log10(kFreqMin)) / (std::log10(fHi) - std::log10(kFreqMin)) * w);
    }
    float y(double v) const {
        const double h = static_cast<double>(r.bottom - r.top);
        return r.top + F(std::clamp((hi - v) / (hi - lo), -50.0, 51.0) * h);
    }
    double xInv(float px) const {
        const double t = static_cast<double>(px - r.left) / static_cast<double>(r.right - r.left);
        return std::pow(10.0, std::log10(kFreqMin) + t * (std::log10(fHi) - std::log10(kFreqMin)));
    }
};

struct SpecLine {
    std::wstring label;
    uint32_t color = col::left;
    const std::vector<double>* db = nullptr;
    float width = 2.0f;
};

struct SpecMarker {
    double freq = 0.0;
    std::wstring label;  // 空なら文字なし
    uint32_t color = col::muted;
    int row = 0;         // 文字を置く段 (0 か 1。隣どうしが重ならないように段をずらす)
    double dotDb[2] = {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
};

inline void drawSpectrumPane(AppState& st, const D2D1_RECT_F& O, const D2D1_RECT_F& bounds, const std::wstring& title,
                             const std::vector<double>& freqAxis, double sampleRate, const std::vector<SpecLine>& lines,
                             const std::vector<SpecMarker>& markers, const std::wstring& markerNote) {
    Renderer& r = st.render;
    const float s = r.scale;
    const float headerH = 28.0f * s;
    const D2D1_RECT_F P = D2D1::RectF(O.left + 58.0f * s, O.top + headerH, O.right - 30.0f * s, O.bottom - 22.0f * s);
    if (P.right - P.left < 60.0f * s || P.bottom - P.top < 40.0f * s) return;
    constexpr int ki = static_cast<int>(PaneKind::Spectrum);
    AxisState& ax = st.axes[ki];

    SpecXf xf;
    xf.r = P;
    xf.fHi = std::min(sampleRate * 0.5, 24000.0);

    // 縦軸: 自動なら、いちばん高い成分の少し上を上端にして、120 dB ぶん見せる
    double mx = -1e300;
    for (const auto& ln : lines) {
        if (!ln.db) continue;
        for (size_t k = 1; k < freqAxis.size() && k < ln.db->size(); ++k) {
            if (freqAxis[k] < kFreqMin || freqAxis[k] > xf.fHi) continue;
            mx = std::max(mx, (*ln.db)[k]);
        }
    }
    double hi = mx > -1e299 ? std::ceil((mx + 3.0) / 10.0) * 10.0 : 0.0;
    hi = std::clamp(hi, -90.0, 20.0);
    double lo = hi - 120.0;
    if (!ax.autoRange) {
        hi = ax.hi;
        lo = ax.lo;
    }
    ax.curLo = lo;
    ax.curHi = hi;
    xf.lo = lo;
    xf.hi = hi;

    PaneRect pr;
    pr.kind = PaneKind::Spectrum;
    pr.plot = P;
    pr.yLo = lo;
    pr.yHi = hi;
    pr.tMax = xf.fHi;
    st.panes.push_back(pr);
    addHit(st, P, HitId::Plot, static_cast<int>(st.panes.size()) - 1);
    drawPaneHeader(st, O, P, ki, markerNote.empty() ? title : title + L" ・ " + markerNote, true);
    r.fill(P, col::bgDeep);

    // 横軸の目盛り (文字が重なるときは、20 / 100 / 1k / 10k を先に置く)
    {
        struct Tick {
            double hz;
            const wchar_t* label;
            bool major;
        };
        static constexpr Tick ticks[] = {{20, L"20", true},     {50, L"50", false},    {100, L"100", true},    {200, L"200", false},
                                         {500, L"500", false},  {1000, L"1k", true},   {2000, L"2k", false},   {5000, L"5k", false},
                                         {10000, L"10k", true}, {20000, L"20k", false}};
        for (const auto& t : ticks) {
            if (t.hz > xf.fHi) continue;
            const float x = xf.x(t.hz);
            r.line(D2D1::Point2F(x, P.top), D2D1::Point2F(x, P.bottom), col::grid);
        }
        const float labelGap = 6.0f * s;
        std::vector<std::pair<float, float>> used;
        for (int pass = 0; pass < 2; ++pass) {
            for (const auto& t : ticks) {
                if ((pass == 0) != t.major || t.hz > xf.fHi) continue;
                const float x = xf.x(t.hz);
                const float half = r.textWidth(r.smC.Get(), t.label) * 0.5f;
                const bool clash = std::any_of(used.begin(), used.end(), [&](const auto& u) {
                    return x - half < u.second + labelGap && x + half > u.first - labelGap;
                });
                if (clash) continue;
                used.push_back({x - half, x + half});
                r.text(r.smC.Get(), t.label, D2D1::RectF(x - 24.0f * s, P.bottom + 2.0f * s, x + 24.0f * s, O.bottom), col::muted);
            }
        }
    }
    // 縦軸の目盛り
    {
        double step = 10.0;
        const int maxCount = std::max(2, static_cast<int>((P.bottom - P.top) / (30.0f * s)));
        const auto ticks = niceTicks(lo, hi, maxCount, step);
        for (double t : ticks) {
            const float y = xf.y(t);
            const bool zero = std::abs(t) < 1e-9;
            r.line(D2D1::Point2F(P.left, y), D2D1::Point2F(P.right, y), zero ? col::zero : col::grid, zero ? 1.4f : 1.0f);
            r.text(r.smR.Get(), tickText(t, step), D2D1::RectF(O.left, y - 9.0f * s, P.left - 6.0f * s, y + 9.0f * s), col::muted);
        }
    }

    r.rt->PushAxisAlignedClip(P, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    // 倍音などの印 (線の下に敷く)
    for (const auto& m : markers) {
        if (m.freq < kFreqMin || m.freq > xf.fHi) continue;
        const float x = xf.x(m.freq);
        r.line(D2D1::Point2F(x, P.top), D2D1::Point2F(x, P.bottom), m.color, 1.0f, 0.5f, true);
    }
    // スペクトル。先に描いた線が太く、後の線が細い (L と R が重なっても両方見える)
    for (const auto& ln : lines) {
        if (!ln.db) continue;
        Segments segs;
        std::vector<D2D1_POINT_2F> cur;
        float lastX = -1e9f;
        for (size_t k = 1; k < freqAxis.size() && k < ln.db->size(); ++k) {
            const double f = freqAxis[k];
            if (f < kFreqMin * 0.9) continue;
            if (f > xf.fHi * 1.1) break;
            const float px = xf.x(f);
            const float py = xf.y((*ln.db)[k]);
            if (!cur.empty() && px - lastX < 1.0f) {  // 同じ画素の列では、いちばん高い点だけ残す
                cur.back().y = std::min(cur.back().y, py);
                continue;
            }
            cur.push_back(D2D1::Point2F(px, py));
            lastX = px;
        }
        if (cur.size() >= 2) segs.push_back(cur);
        r.path(segs, ln.color, ln.width, 1.0f, false);
    }
    // 印の文字と、ピークの点
    for (const auto& m : markers) {
        if (m.freq < kFreqMin || m.freq > xf.fHi) continue;
        const float x = xf.x(m.freq);
        if (!m.label.empty()) {
            const float ty = P.top + 2.0f * s + F(m.row) * 13.0f * s;
            r.text(r.smC.Get(), m.label, D2D1::RectF(x - 14.0f * s, ty, x + 14.0f * s, ty + 13.0f * s), m.color);
        }
        for (int c = 0; c < 2; ++c) {
            if (!std::isfinite(m.dotDb[c]) || m.dotDb[c] < -299.0) continue;
            r.circle(D2D1::Point2F(x, xf.y(m.dotDb[c])), 3.5f * s, c == 0 ? col::left : col::right, false, 1.6f);
        }
    }
    if (inRect(P, st.mouseX, st.mouseY) && st.dragParam < 0 && st.dragTop < 0) {
        const float mx2 = F(st.mouseX);
        r.line(D2D1::Point2F(mx2, P.top), D2D1::Point2F(mx2, P.bottom), col::muted, 1.0f, 0.7f, true);
    }
    r.rt->PopAxisAlignedClip();
    r.frame(P, col::border);

    std::vector<LegendItem> items;
    for (const auto& ln : lines) items.push_back({ln.label, ln.color, false});
    // 低いウィンドウでは、凡例が上部の倍音番号 (P.top + 28*s) に重ならないよう、見出しのボタンの左へ逃がす
    const float legH = 26.0f * s;
    if (P.bottom - legH - 6.0f * s >= P.top + 30.0f * s) {
        drawLegendItems(st, P, items, false, L"", 0.0f, true, true);
    } else {
        float w = 4.0f * s;
        for (const auto& se : items) w += r.textWidth(r.sm.Get(), se.label) + 34.0f * s;
        const float btnW = (P.right - P.left < 420.0f * s) ? 142.0f * s : 162.0f * s;
        const float lx = P.right - btnW - w - 6.0f * s;
        if (lx > P.left + 80.0f * s) {
            const D2D1_RECT_F box = rectWH(lx, O.top + 3.0f * s, w, 22.0f * s);
            r.fill(box, col::bg, 0.92f);
            r.frame(box, col::border);
            float x = box.left + 6.0f * s;
            const float cy = (box.top + box.bottom) * 0.5f;
            for (const auto& se : items) {
                r.line(D2D1::Point2F(x, cy), D2D1::Point2F(x + 14.0f * s, cy), se.color, 2.2f);
                const float tw = r.textWidth(r.sm.Get(), se.label);
                r.text(r.sm.Get(), se.label, D2D1::RectF(x + 18.0f * s, box.top, x + 18.0f * s + tw + 4.0f * s, box.bottom), col::text);
                x += tw + 34.0f * s;
            }
        }
    }

    // カーソルの周波数と、L と R の値 (近くのピーク)
    if (inRect(P, st.mouseX, st.mouseY) && st.dragParam < 0 && st.dragTop < 0 && st.openCombo < 0) {
        const double f0 = xf.xInv(F(st.mouseX) - 3.0f * s);
        const double f1 = xf.xInv(F(st.mouseX) + 3.0f * s);
        const double fc = xf.xInv(F(st.mouseX));
        std::vector<std::wstring> rows;
        std::vector<uint32_t> colors;
        std::vector<bool> dashes;
        for (const auto& ln : lines) {
            if (!ln.db) continue;
            double best = -1e300;
            for (size_t k = 1; k < freqAxis.size() && k < ln.db->size(); ++k) {
                if (freqAxis[k] < f0) continue;
                if (freqAxis[k] > f1) break;
                best = std::max(best, (*ln.db)[k]);
            }
            if (best < -1e299) best = dsp_scope::valueAtFreq(freqAxis, *ln.db, fc);
            rows.push_back(wfmt(L"%-4ls %ls dB", ln.label.c_str(), fmtDb(best, L"%+8.2f").c_str()));
            colors.push_back(ln.color);
            dashes.push_back(false);
        }
        drawTipBox(st, bounds.right, bounds.bottom, fmtFreq(fc), rows, colors, dashes);
    }
}

// ---- 表 ----

struct TableBlock {
    std::wstring title;
    std::vector<std::wstring> head;
    std::vector<uint32_t> headColor;
    std::vector<float> colFr;  // 列の幅の割合 (合計 1)
    std::vector<std::vector<std::wstring>> rows;
    bool twoUp = false;  // 行が多いとき、半分ずつ左右に並べて低くする
};

inline int tableRowsShown(const TableBlock& t) {
    const int n = static_cast<int>(t.rows.size());
    return t.twoUp ? (n + 1) / 2 : n;
}

inline float tableHeight(const Renderer& r, const TableBlock& t) {
    return (2.0f + F(tableRowsShown(t))) * 20.0f * r.scale + 8.0f * r.scale;
}

inline std::vector<float> tableColFractions(Renderer& r, const TableBlock& t, float groupW) {
    const float s = r.scale;
    const size_t cols = t.head.size();
    std::vector<float> req(cols, 0.0f);
    for (size_t c = 0; c < cols; ++c) {
        req[c] = r.textWidth(c == 0 ? r.sm.Get() : r.smR.Get(), t.head[c]);
    }
    for (const auto& row : t.rows) {
        for (size_t c = 0; c < cols && c < row.size(); ++c) {
            req[c] = std::max(req[c], r.textWidth(c == 0 ? r.sm.Get() : r.mono.Get(), row[c]));
        }
    }
    float total = 0.0f;
    for (size_t c = 0; c < cols; ++c) {
        req[c] += (c == 0 ? 8.0f : 6.0f) * s;
        total += req[c];
    }
    std::vector<float> fr(cols, 1.0f / F(static_cast<int>(std::max<size_t>(1, cols))));
    if (total > 0.0f && groupW > 0.0f) {
        if (total <= groupW) {
            // 余りがあれば数値列に少し広げる
            const float extra = (groupW - total) / F(static_cast<int>(cols));
            for (size_t c = 0; c < cols; ++c) fr[c] = (req[c] + extra) / groupW;
        } else {
            for (size_t c = 0; c < cols; ++c) fr[c] = req[c] / total;
        }
    }
    return fr;
}

inline float tableMinWidth(Renderer& r, const TableBlock& t) {
    const float s = r.scale;
    const size_t cols = t.head.size();
    float total = 16.0f * s;
    for (size_t c = 0; c < cols; ++c) {
        float w = r.textWidth(c == 0 ? r.sm.Get() : r.smR.Get(), t.head[c]);
        for (const auto& row : t.rows) {
            if (c < row.size()) w = std::max(w, r.textWidth(c == 0 ? r.sm.Get() : r.mono.Get(), row[c]));
        }
        total += w + (c == 0 ? 8.0f : 6.0f) * s;
    }
    return total;
}

inline void drawTable(AppState& st, const D2D1_RECT_F& rc, const TableBlock& t) {
    Renderer& r = st.render;
    const float s = r.scale;
    r.fill(rc, col::strip);
    r.frame(rc, col::border);
    r.rt->PushAxisAlignedClip(rc, D2D1_ANTIALIAS_MODE_ALIASED);
    const float pad = 8.0f * s;
    const float rowH = 20.0f * s;
    r.text(r.bodyBold.Get(), t.title, D2D1::RectF(rc.left + pad, rc.top + 2.0f * s, rc.right - pad, rc.top + 2.0f * s + rowH), col::text);
    const int groups = t.twoUp ? 2 : 1;
    const float groupGap = 12.0f * s;
    const float groupW = (rc.right - rc.left - 2.0f * pad - groupGap * F(groups - 1)) / F(groups);
    const auto fr = tableColFractions(r, t, groupW);
    const int perGroup = tableRowsShown(t);
    for (int g = 0; g < groups; ++g) {
        const float gx = rc.left + pad + F(g) * (groupW + groupGap);
        auto cell = [&](size_t c, float y, const std::wstring& txt, uint32_t color, bool header) {
            float x0 = gx;
            for (size_t i = 0; i < c; ++i) x0 += groupW * fr[i];
            const D2D1_RECT_F cr = D2D1::RectF(x0, y, x0 + groupW * fr[c], y + rowH);
            if (c == 0) {
                r.text(r.sm.Get(), txt, cr, color);
            } else if (header) {
                r.text(r.smR.Get(), txt, D2D1::RectF(cr.left, cr.top, cr.right - 2.0f * s, cr.bottom), color);
            } else {
                const float w = r.textWidth(r.mono.Get(), txt);
                r.text(r.mono.Get(), txt, D2D1::RectF(cr.right - 2.0f * s - w, cr.top, cr.right, cr.bottom), color);
            }
        };
        float y = rc.top + 2.0f * s + rowH;
        for (size_t c = 0; c < t.head.size(); ++c) cell(c, y, t.head[c], t.headColor[c], true);
        y += rowH;
        r.line(D2D1::Point2F(gx, y - 1.0f), D2D1::Point2F(gx + groupW, y - 1.0f), col::border);
        for (int i = 0; i < perGroup; ++i) {
            const size_t idx = static_cast<size_t>(g * perGroup + i);
            if (idx >= t.rows.size()) break;
            const auto& row = t.rows[idx];
            for (size_t c = 0; c < row.size() && c < fr.size(); ++c) cell(c, y, row[c], c == 0 ? col::muted : col::text, false);
            y += rowH;
        }
    }
    r.rt->PopAxisAlignedClip();
}

// 領域を、スペクトルと 2 つの表に分ける。広ければ表を右に積み、狭ければ表を下に並べる (2 つ目の表は左右 2 組にして低くする)
inline void layoutSpecTables(Renderer& rd, const D2D1_RECT_F& A, TableBlock& b1, TableBlock& b2, D2D1_RECT_F& spec,
                             D2D1_RECT_F& t1, D2D1_RECT_F& t2) {
    const float s = rd.scale;
    const float gap = 8.0f * s;
    const float W = A.right - A.left;
    const float H = A.bottom - A.top;
    b2.twoUp = false;
    const float h1 = tableHeight(rd, b1);
    float h2 = tableHeight(rd, b2);
    if (W >= 900.0f * s && H >= h1 + h2 + gap) {
        const float colW = 300.0f * s;
        spec = D2D1::RectF(A.left, A.top, A.right - colW - gap, A.bottom);
        t1 = D2D1::RectF(A.right - colW, A.top, A.right, A.top + h1);
        t2 = D2D1::RectF(A.right - colW, t1.bottom + gap, A.right, t1.bottom + gap + h2);
        return;
    }
    b2.twoUp = true;
    h2 = tableHeight(rd, b2);
    const float th = std::min(std::max(h1, h2), H * 0.55f);
    const float w1 = std::clamp(tableMinWidth(rd, b1), (W - gap) * 0.31f, (W - gap) * 0.44f);
    spec = D2D1::RectF(A.left, A.top, A.right, A.bottom - th - gap);
    t1 = D2D1::RectF(A.left, A.bottom - th, A.left + w1, A.bottom);
    t2 = D2D1::RectF(A.left + w1 + gap, A.bottom - th, A.right, A.bottom);
}

// 結果がまだ無いときの表示。描けるなら true
inline bool drawGate(AppState& st, const D2D1_RECT_F& area, bool hasResult, bool ok, const std::string& error) {
    Renderer& r = st.render;
    const float s = r.scale;
    if (st.targets.empty() && !hasResult && !st.measuring) {
        drawGuide(st, area);
        return false;
    }
    const D2D1_RECT_F msg = D2D1::RectF(area.left + 24.0f * s, area.top + 20.0f * s, area.right - 24.0f * s, area.top + 48.0f * s);
    if (!hasResult) {
        r.text(r.body.Get(), st.measuring ? L"測定しています…" : L"測定結果がありません", msg, col::muted);
        return false;
    }
    if (!ok) {
        r.text(r.body.Get(), L"測定できませんでした: " + utf8ToWide(error), msg, col::error);
        return false;
    }
    return true;
}

inline D2D1_RECT_F contentArea(const D2D1_RECT_F& area, float s) {
    const float m = 8.0f * s;
    return D2D1::RectF(area.left + m, area.top + 2.0f * s, area.right - m, area.bottom - m);
}

// ---- 高調波 ----

inline void drawHarmonic(AppState& st, const D2D1_RECT_F& area) {
    Renderer& r = st.render;
    const float s = r.scale;
    const auto h = st.harmonic;
    if (!drawGate(st, area, h != nullptr, h && h->ok, h ? h->error : std::string())) return;
    const bool stereo = h->outCh >= 2;

    TableBlock t1;
    t1.title = wfmt(L"%ls ・ %.1f dBFS", fmtFreq(h->freqHz).c_str(), h->levelDb);
    t1.colFr = stereo ? std::vector<float>{0.42f, 0.29f, 0.29f} : std::vector<float>{0.5f, 0.5f};
    t1.head = stereo ? std::vector<std::wstring>{L"", L"L", L"R"} : std::vector<std::wstring>{L"", L"出力"};
    t1.headColor = stereo ? std::vector<uint32_t>{col::muted, col::left, col::right} : std::vector<uint32_t>{col::muted, col::left};
    auto row = [&](const wchar_t* name, auto get) {
        std::vector<std::wstring> v{name};
        for (int c = 0; c < (stereo ? 2 : 1); ++c) v.push_back(h->ch[c].valid ? get(h->ch[c]) : std::wstring(L"---"));
        t1.rows.push_back(std::move(v));
    };
    row(L"基本波 dBFS", [](const dsp_scope::HarmonicChannel& c) { return fmtDb(c.fundDb); });
    row(L"THD [%]", [](const dsp_scope::HarmonicChannel& c) { return fmtPct(c.thdPercent); });
    row(L"THD [dB]", [](const dsp_scope::HarmonicChannel& c) { return fmtDb(c.thdDb); });
    row(L"THD+N [%]", [](const dsp_scope::HarmonicChannel& c) { return fmtPct(c.thdnPercent); });
    row(L"THD+N [dB]", [](const dsp_scope::HarmonicChannel& c) { return fmtDb(c.thdnDb); });

    TableBlock t2;
    t2.title = L"倍音 (基本波との比 [dB])";
    t2.colFr = stereo ? std::vector<float>{0.14f, 0.32f, 0.27f, 0.27f} : std::vector<float>{0.2f, 0.4f, 0.4f};
    t2.head = stereo ? std::vector<std::wstring>{L"次数", L"Hz", L"L", L"R"} : std::vector<std::wstring>{L"次数", L"周波数", L"出力"};
    t2.headColor = stereo ? std::vector<uint32_t>{col::muted, col::muted, col::left, col::right}
                          : std::vector<uint32_t>{col::muted, col::muted, col::left};
    for (int n = 2; n <= dsp_scope::kMaxHarmonic; ++n) {
        const double f = n * h->freqHz;
        std::vector<std::wstring> v{wfmt(L"%d", n), f < h->sampleRate * 0.5 ? fmtFreqShort(f) : std::wstring(L"---")};
        for (int c = 0; c < (stereo ? 2 : 1); ++c)
            v.push_back(h->ch[c].valid && std::isfinite(h->ch[c].harmDb[n]) ? fmtDb(h->ch[c].harmDb[n]) : std::wstring(L"---"));
        t2.rows.push_back(std::move(v));
    }

    D2D1_RECT_F spec{}, r1{}, r2{};
    layoutSpecTables(r, contentArea(area, s), t1, t2, spec, r1, r2);

    std::vector<SpecLine> lines;
    if (stereo) {
        lines.push_back({L"L", col::left, &h->ch[0].spectrumDb, 2.6f});
        lines.push_back({L"R", col::right, &h->ch[1].spectrumDb, 1.4f});
    } else {
        lines.push_back({L"出力", col::left, &h->ch[0].spectrumDb, 2.0f});
    }
    std::vector<SpecMarker> markers;
    for (int n = 1; n <= dsp_scope::kMaxHarmonic; ++n) {
        const double f = n * h->freqHz;
        if (f >= h->sampleRate * 0.5) break;
        SpecMarker m;
        m.freq = f;
        m.label = wfmt(L"%d", n);
        m.color = n == 1 ? col::text : col::warn;
        m.row = n % 2;
        for (int c = 0; c < (stereo ? 2 : 1); ++c) {
            if (!h->ch[c].valid) continue;
            m.dotDb[c] = n == 1 ? h->ch[c].fundDb : h->ch[c].harmAbsDb[n];
        }
        markers.push_back(m);
    }
    drawSpectrumPane(st, spec, area, L"出力のスペクトル (dBFS)", h->freqAxis, h->sampleRate, lines, markers, L"破線の数字は倍音の次数");
    drawTable(st, r1, t1);
    drawTable(st, r2, t2);
}

// ---- IMD ----

inline void drawImd(AppState& st, const D2D1_RECT_F& area) {
    Renderer& r = st.render;
    const float s = r.scale;
    const auto d = st.imd;
    if (!drawGate(st, area, d != nullptr, d && d->ok, d ? d->error : std::string())) return;
    const bool stereo = d->outCh >= 2;
    const bool smpte = d->kind == dsp_scope::ImdKind::Smpte;

    TableBlock t1;
    t1.title = wfmt(L"%ls %ls ・ %.1f dBFS", imdKindLabel(static_cast<int>(d->kind)), smpte ? L"4:1" : L"1:1", d->levelDb);
    t1.colFr = stereo ? std::vector<float>{0.42f, 0.29f, 0.29f} : std::vector<float>{0.5f, 0.5f};
    t1.head = stereo ? std::vector<std::wstring>{L"", L"L", L"R"} : std::vector<std::wstring>{L"", L"出力"};
    t1.headColor = stereo ? std::vector<uint32_t>{col::muted, col::left, col::right} : std::vector<uint32_t>{col::muted, col::left};
    auto row = [&](const std::wstring& name, auto get) {
        std::vector<std::wstring> v{name};
        for (int c = 0; c < (stereo ? 2 : 1); ++c) v.push_back(d->ch[c].valid ? get(d->ch[c]) : std::wstring(L"---"));
        t1.rows.push_back(std::move(v));
    };
    row(L"IMD [%]", [](const dsp_scope::ImdChannel& c) { return fmtPct(c.imdPercent); });
    row(L"IMD [dB]", [](const dsp_scope::ImdChannel& c) { return fmtDb(c.imdDb); });
    row(L"f1 " + fmtFreqShort(d->toneHz[0]), [](const dsp_scope::ImdChannel& c) { return fmtDb(c.toneDb[0]); });
    row(L"f2 " + fmtFreqShort(d->toneHz[1]), [](const dsp_scope::ImdChannel& c) { return fmtDb(c.toneDb[1]); });

    TableBlock t2;
    t2.title = L"混変調の成分 [dBFS]";
    t2.colFr = stereo ? std::vector<float>{0.30f, 0.24f, 0.23f, 0.23f} : std::vector<float>{0.3f, 0.35f, 0.35f};
    t2.head = stereo ? std::vector<std::wstring>{L"成分", L"Hz", L"L", L"R"} : std::vector<std::wstring>{L"成分", L"周波数", L"出力"};
    t2.headColor = stereo ? std::vector<uint32_t>{col::muted, col::muted, col::left, col::right}
                          : std::vector<uint32_t>{col::muted, col::muted, col::left};
    for (size_t i = 0; i < d->ch[0].components.size(); ++i) {
        const auto& comp = d->ch[0].components[i];
        std::vector<std::wstring> v{utf8ToWide(comp.label), comp.valid ? fmtFreqShort(comp.freqHz) : std::wstring(L"---")};
        for (int c = 0; c < (stereo ? 2 : 1); ++c)
            v.push_back(d->ch[c].valid && d->ch[c].components[i].valid ? fmtDb(d->ch[c].components[i].db) : std::wstring(L"---"));
        t2.rows.push_back(std::move(v));
    }

    D2D1_RECT_F spec{}, r1{}, r2{};
    layoutSpecTables(r, contentArea(area, s), t1, t2, spec, r1, r2);

    std::vector<SpecLine> lines;
    if (stereo) {
        lines.push_back({L"L", col::left, &d->ch[0].spectrumDb, 2.6f});
        lines.push_back({L"R", col::right, &d->ch[1].spectrumDb, 1.4f});
    } else {
        lines.push_back({L"出力", col::left, &d->ch[0].spectrumDb, 2.0f});
    }
    std::vector<SpecMarker> markers;
    for (int i = 0; i < 2; ++i) {
        SpecMarker m;
        m.freq = d->toneHz[i];
        m.label = i == 0 ? L"f1" : L"f2";
        m.color = col::text;
        m.row = i;
        for (int c = 0; c < (stereo ? 2 : 1); ++c)
            if (d->ch[c].valid) m.dotDb[c] = d->ch[c].toneDb[i];
        markers.push_back(m);
    }
    for (size_t i = 0; i < d->ch[0].components.size(); ++i) {
        const auto& comp = d->ch[0].components[i];
        if (!comp.valid) continue;
        SpecMarker m;
        m.freq = comp.freqHz;
        m.color = col::warn;
        for (int c = 0; c < (stereo ? 2 : 1); ++c)
            if (d->ch[c].valid) m.dotDb[c] = d->ch[c].components[i].db;
        markers.push_back(m);
    }
    drawSpectrumPane(st, spec, area, L"出力のスペクトル (dBFS)", d->freqAxis, d->sampleRate, lines, markers, L"黄の破線は混変調の成分");
    drawTable(st, r1, t1);
    drawTable(st, r2, t2);
}

// ---- オシロスコープ ----

inline void drawWavePane(AppState& st, const D2D1_RECT_F& O, const D2D1_RECT_F& bounds, const std::wstring& title,
                         const std::vector<double>* ch0, const std::vector<double>* ch1, double sampleRate, double yMax,
                         bool buttons, const wchar_t* name0, const wchar_t* name1) {
    Renderer& r = st.render;
    const float s = r.scale;
    const float headerH = 28.0f * s;
    const D2D1_RECT_F P = D2D1::RectF(O.left + 58.0f * s, O.top + headerH, O.right - 14.0f * s, O.bottom - 22.0f * s);
    if (P.right - P.left < 60.0f * s || P.bottom - P.top < 30.0f * s || !ch0 || ch0->empty()) return;
    constexpr int ki = static_cast<int>(PaneKind::Wave);
    AxisState& ax = st.axes[ki];
    double lo = -yMax;
    double hi = yMax;
    if (!ax.autoRange) {
        lo = ax.lo;
        hi = ax.hi;
    }
    if (buttons) {  // 入力と出力は同じ範囲 (自動のときの範囲を、手動に切り替えるときの出発点にする)
        ax.curLo = lo;
        ax.curHi = hi;
    }
    const size_t n = ch0->size();
    const double tMs = static_cast<double>(n - 1) / sampleRate * 1000.0;

    PaneXf xf;
    xf.r = P;
    xf.freq = false;
    xf.tMax = std::max(tMs, 1e-6);
    xf.lo = lo;
    xf.hi = hi;

    PaneRect pr;
    pr.kind = PaneKind::Wave;
    pr.plot = P;
    pr.yLo = lo;
    pr.yHi = hi;
    pr.tMax = xf.tMax;
    st.panes.push_back(pr);
    addHit(st, P, HitId::Plot, static_cast<int>(st.panes.size()) - 1);
    drawPaneHeader(st, O, P, ki, title, buttons);
    r.fill(P, col::bgDeep);

    {
        double step = 1.0;
        const auto ticks = niceTicks(0.0, xf.tMax, std::max(2, static_cast<int>((P.right - P.left) / (80.0f * s))), step);
        for (double t : ticks) {
            const float x = xf.x(t);
            r.line(D2D1::Point2F(x, P.top), D2D1::Point2F(x, P.bottom), col::grid);
            r.text(r.smC.Get(), tickText(t, step) + L" ms", D2D1::RectF(x - 30.0f * s, P.bottom + 2.0f * s, x + 30.0f * s, O.bottom), col::muted);
        }
    }
    {
        double step = 1.0;
        const auto ticks = niceTicks(lo, hi, std::max(2, static_cast<int>((P.bottom - P.top) / (30.0f * s))), step);
        for (double t : ticks) {
            const float y = xf.y(t);
            const bool zero = std::abs(t) < step * 1e-6;
            r.line(D2D1::Point2F(P.left, y), D2D1::Point2F(P.right, y), zero ? col::zero : col::grid, zero ? 1.4f : 1.0f);
            r.text(r.smR.Get(), tickText(t, step), D2D1::RectF(O.left, y - 9.0f * s, P.left - 6.0f * s, y + 9.0f * s), col::muted);
        }
    }

    auto curve = [&](const std::vector<double>& v, uint32_t color, float width) {
        Segments segs;
        std::vector<D2D1_POINT_2F> cur;
        const float pw = std::max(1.0f, P.right - P.left);
        const double perPx = static_cast<double>(v.size()) / pw;
        if (perPx <= 2.0) {
            for (size_t i = 0; i < v.size(); ++i)
                cur.push_back(D2D1::Point2F(xf.x(static_cast<double>(i) / sampleRate * 1000.0), xf.y(v[i])));
        } else {  // サンプルが画素より多いときは、画素の列ごとに最小と最大だけを結ぶ
            const size_t cols = static_cast<size_t>(pw);
            for (size_t c = 0; c < cols; ++c) {
                const size_t a = static_cast<size_t>(static_cast<double>(c) * perPx);
                const size_t b = std::min(v.size(), static_cast<size_t>(static_cast<double>(c + 1) * perPx) + 1);
                if (a >= b) continue;
                size_t imin = a, imax = a;
                for (size_t i = a; i < b; ++i) {
                    if (v[i] < v[imin]) imin = i;
                    if (v[i] > v[imax]) imax = i;
                }
                const size_t first = std::min(imin, imax), second = std::max(imin, imax);
                const float x = P.left + F(static_cast<int>(c));
                cur.push_back(D2D1::Point2F(x, xf.y(v[first])));
                if (second != first) cur.push_back(D2D1::Point2F(x + 0.5f, xf.y(v[second])));
            }
        }
        if (cur.size() >= 2) segs.push_back(cur);
        r.path(segs, color, width, 1.0f, false);
    };
    r.rt->PushAxisAlignedClip(P, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    curve(*ch0, col::left, ch1 ? 2.6f : 2.0f);
    if (ch1 && !ch1->empty()) curve(*ch1, col::right, 1.4f);
    if (inRect(P, st.mouseX, st.mouseY) && st.dragParam < 0 && st.dragTop < 0) {
        const float mx = F(st.mouseX);
        r.line(D2D1::Point2F(mx, P.top), D2D1::Point2F(mx, P.bottom), col::muted, 1.0f, 0.7f, true);
    }
    r.rt->PopAxisAlignedClip();
    r.frame(P, col::border);

    std::vector<LegendItem> items{{name0, col::left, false}};
    if (ch1) items.push_back({name1, col::right, false});
    drawLegendItems(st, P, items, false, L"", 0.0f, true, false);

    if (inRect(P, st.mouseX, st.mouseY) && st.dragParam < 0 && st.dragTop < 0 && st.openCombo < 0) {
        const double t = xf.xInv(F(st.mouseX));
        const size_t idx = std::min(n - 1, static_cast<size_t>(std::max(0.0, std::round(t * 1e-3 * sampleRate))));
        std::vector<std::wstring> rows{wfmt(L"%-4ls %+.5f", name0, (*ch0)[idx])};
        std::vector<uint32_t> colors{col::left};
        std::vector<bool> dashes{false};
        if (ch1 && idx < ch1->size()) {
            rows.push_back(wfmt(L"%-4ls %+.5f", name1, (*ch1)[idx]));
            colors.push_back(col::right);
            dashes.push_back(false);
        }
        drawTipBox(st, bounds.right, bounds.bottom, wfmt(L"%.3f ms (%zu サンプル目)", t, idx), rows, colors, dashes);
    }
}

inline void drawGoniometer(AppState& st, const D2D1_RECT_F& G, const dsp_scope::ScopeResult& d) {
    Renderer& r = st.render;
    const float s = r.scale;
    r.fill(G, col::bgDeep);
    const float cx = (G.left + G.right) * 0.5f;
    const float cy = (G.top + G.bottom) * 0.5f;
    const float half = (G.right - G.left) * 0.5f * 0.92f;
    // 軸と対角線 (L と R の向き)
    r.line(D2D1::Point2F(G.left, cy), D2D1::Point2F(G.right, cy), col::zero);
    r.line(D2D1::Point2F(cx, G.top), D2D1::Point2F(cx, G.bottom), col::zero);
    r.line(D2D1::Point2F(cx - half, cy + half), D2D1::Point2F(cx + half, cy - half), col::grid, 1.0f, 1.0f, true);
    r.line(D2D1::Point2F(cx - half, cy - half), D2D1::Point2F(cx + half, cy + half), col::grid, 1.0f, 1.0f, true);
    r.circle(D2D1::Point2F(cx, cy), half, col::grid, false, 1.0f);
    double peak = 0.0;
    for (size_t i = 0; i < d.mid.size(); ++i) peak = std::max({peak, std::abs(d.mid[i]), std::abs(d.side[i])});
    const double range = std::max(0.05, peak * 1.15);
    r.rt->PushAxisAlignedClip(G, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const size_t n = d.mid.size();
    const size_t maxPts = 6000;
    const size_t stride = std::max<size_t>(1, n / maxPts);
    if (d.wave == dsp_scope::Waveform::Noise) {
        for (size_t i = 0; i < n; i += stride) {
            const float x = cx + F(d.side[i] / range) * half;
            const float y = cy - F(d.mid[i] / range) * half;
            r.fill(D2D1::RectF(x - 1.0f, y - 1.0f, x + 1.0f, y + 1.0f), col::mid, 0.7f);
        }
    } else {
        Segments segs;
        std::vector<D2D1_POINT_2F> cur;
        for (size_t i = 0; i < n; i += stride)
            cur.push_back(D2D1::Point2F(cx + F(d.side[i] / range) * half, cy - F(d.mid[i] / range) * half));
        if (cur.size() >= 2) segs.push_back(cur);
        r.path(segs, col::mid, 1.6f, 0.9f, false);
    }
    r.rt->PopAxisAlignedClip();
    r.frame(G, col::border);
    // 軸の名前 (枠の内側)
    r.text(r.sm.Get(), L"Mid", D2D1::RectF(cx + 5.0f * s, G.top + 2.0f * s, cx + 50.0f * s, G.top + 16.0f * s), col::muted);
    r.text(r.smR.Get(), L"Side", D2D1::RectF(G.right - 60.0f * s, cy - 16.0f * s, G.right - 4.0f * s, cy - 2.0f * s), col::muted);
    r.text(r.sm.Get(), L"R", D2D1::RectF(G.left + 4.0f * s, G.top + 2.0f * s, G.left + 24.0f * s, G.top + 16.0f * s), col::right);
    r.text(r.smR.Get(), L"L", D2D1::RectF(G.right - 24.0f * s, G.top + 2.0f * s, G.right - 4.0f * s, G.top + 16.0f * s), col::left);
    r.text(r.sm.Get(), wfmt(L"±%.3g", range), D2D1::RectF(G.left + 4.0f * s, G.bottom - 16.0f * s, G.left + 90.0f * s, G.bottom - 2.0f * s), col::faint);
}

inline void drawCorrelation(AppState& st, const D2D1_RECT_F& C, double corr) {
    Renderer& r = st.render;
    const float s = r.scale;
    r.text(r.body.Get(), L"相関 (L と R)", D2D1::RectF(C.left, C.top, C.left + 120.0f * s, C.top + 22.0f * s), col::text);
    const std::wstring val = std::isfinite(corr) ? wfmt(L"%+.3f", corr) : std::wstring(L"---");
    r.text(r.bodyBold.Get(), val, D2D1::RectF(C.right - 90.0f * s, C.top, C.right, C.top + 22.0f * s), col::text);
    const D2D1_RECT_F track = D2D1::RectF(C.left + 14.0f * s, C.top + 28.0f * s, C.right - 14.0f * s, C.top + 44.0f * s);
    r.fill(track, col::bgDeep);
    r.frame(track, col::border);
    const float cx = (track.left + track.right) * 0.5f;
    if (std::isfinite(corr)) {
        const float x = cx + F(corr) * (track.right - track.left) * 0.5f;
        const D2D1_RECT_F bar = D2D1::RectF(std::min(cx, x), track.top + 2.0f * s, std::max(cx, x), track.bottom - 2.0f * s);
        r.fill(bar, corr >= 0.0 ? col::mid : col::error, 0.85f);
    }
    r.line(D2D1::Point2F(cx, track.top - 3.0f * s), D2D1::Point2F(cx, track.bottom + 3.0f * s), col::muted);
    const float ly = track.bottom + 2.0f * s;
    r.text(r.sm.Get(), L"-1", D2D1::RectF(track.left, ly, track.left + 40.0f * s, ly + 14.0f * s), col::muted);
    r.text(r.smC.Get(), L"0", D2D1::RectF(cx - 20.0f * s, ly, cx + 20.0f * s, ly + 14.0f * s), col::muted);
    r.text(r.smR.Get(), L"+1", D2D1::RectF(track.right - 40.0f * s, ly, track.right, ly + 14.0f * s), col::muted);
}

inline void drawScope(AppState& st, const D2D1_RECT_F& area) {
    Renderer& r = st.render;
    const float s = r.scale;
    const auto d = st.scope;
    if (!drawGate(st, area, d != nullptr, d && d->ok, d ? d->error : std::string())) return;
    const D2D1_RECT_F A = contentArea(area, s);
    const float gap = 8.0f * s;
    const bool stereoOut = d->outCh >= 2;
    const float W = A.right - A.left;
    const float H = A.bottom - A.top;
    const float rightW = stereoOut ? std::clamp(std::min(W * 0.38f, H - 90.0f * s), 190.0f * s, 380.0f * s) : 0.0f;
    const D2D1_RECT_F left = D2D1::RectF(A.left, A.top, A.right - rightW - (rightW > 0 ? gap : 0.0f), A.bottom);

    // 入力と出力は同じ縦の範囲で並べる
    double peak = 0.0;
    for (int c = 0; c < 2; ++c) {
        for (double v : d->in[c]) peak = std::max(peak, std::abs(v));
        for (double v : d->out[c]) peak = std::max(peak, std::abs(v));
    }
    const double yMax = std::max(0.05, peak * 1.15);

    const float hh = (left.bottom - left.top - gap) * 0.5f;
    const D2D1_RECT_F top = D2D1::RectF(left.left, left.top, left.right, left.top + hh);
    const D2D1_RECT_F bot = D2D1::RectF(left.left, left.top + hh + gap, left.right, left.bottom);
    const bool in2 = d->inCh >= 2 && !d->in[1].empty();
    drawWavePane(st, top, area, L"入力の波形", &d->in[0], in2 ? &d->in[1] : nullptr, d->sampleRate, yMax, true,
                 in2 ? L"L" : L"入力", L"R");
    drawWavePane(st, bot, area, L"出力の波形", &d->out[0], stereoOut ? &d->out[1] : nullptr, d->sampleRate, yMax, false,
                 stereoOut ? L"L" : L"出力", L"R");

    if (stereoOut) {
        const float x0 = A.right - rightW;
        r.text(r.body.Get(), L"ゴニオメーター (縦 Mid、横 Side)", D2D1::RectF(x0, A.top, A.right, A.top + 26.0f * s), col::text);
        const float corrH = 64.0f * s;
        const float availH = A.bottom - A.top - 30.0f * s - corrH - gap;
        const float size = std::max(60.0f * s, std::min(rightW, availH));
        const D2D1_RECT_F G = rectWH(x0 + (rightW - size) * 0.5f, A.top + 28.0f * s, size, size);
        drawGoniometer(st, G, *d);
        const D2D1_RECT_F C = D2D1::RectF(x0, G.bottom + gap, A.right, G.bottom + gap + corrH);
        drawCorrelation(st, C, d->correlation);
        st.gonioRect = G;
        st.corrRect = C;
    }
}

// ---- Hammerstein ----

inline uint32_t hammersteinOrderColor(int k) {
    static constexpr uint32_t colors[10] = {
        col::text,  col::left,  col::right, col::mid,    col::side,
        0xFF6B8B,   0x7CE8FF,   0xB8E986,   col::warn,   0xC792EA,  // 5 次は 2 次 (橙) と見分けられる色に
    };
    return colors[std::clamp(k, 1, 9)];
}

inline void drawHammerstein(AppState& st, const D2D1_RECT_F& area) {
    Renderer& r = st.render;
    const float s = r.scale;
    const auto h = st.hammerstein;
    if (!drawGate(st, area, h != nullptr, h && h->ok, h ? h->error : std::string())) return;

    const D2D1_RECT_F O = contentArea(area, s);
    const float headerH = 28.0f * s;
    const D2D1_RECT_F P = D2D1::RectF(O.left + 58.0f * s, O.top + headerH, O.right - 30.0f * s, O.bottom - 22.0f * s);
    if (P.right - P.left < 60.0f * s || P.bottom - P.top < 40.0f * s) return;

    const int ch = h->outCh >= 2 ? std::clamp(st.hammersteinCh, 0, 1) : 0;
    const auto& hc = h->ch[ch];
    constexpr int ki = static_cast<int>(PaneKind::Hammerstein);
    AxisState& ax = st.axes[ki];

    SpecXf xf;
    xf.r = P;
    xf.fHi = std::min(h->sampleRate * 0.5, 24000.0);

    double mn = 1e300, mx = -1e300;
    for (int k = 1; k <= h->maxOrder; ++k) {
        const auto& db = hc.orderDb[k];
        for (size_t i = 1; i < h->freqAxis.size() && i < db.size(); ++i) {
            if (h->freqAxis[i] < kFreqMin || h->freqAxis[i] > xf.fHi) continue;
            if (!std::isfinite(db[i])) continue;
            mn = std::min(mn, db[i]);
            mx = std::max(mx, db[i]);
        }
    }
    double hi = mx > -1e299 ? std::ceil((mx + 4.0) / 10.0) * 10.0 : 10.0;
    hi = std::clamp(hi, -60.0, 30.0);
    double lo = std::max(hi - 120.0, mn < 1e299 ? std::floor((mn - 4.0) / 10.0) * 10.0 : -110.0);
    if (hi - lo < 30.0) lo = hi - 30.0;
    if (!ax.autoRange) {
        hi = ax.hi;
        lo = ax.lo;
    }
    ax.curLo = lo;
    ax.curHi = hi;
    xf.lo = lo;
    xf.hi = hi;

    PaneRect pr;
    pr.kind = PaneKind::Hammerstein;
    pr.plot = P;
    pr.yLo = lo;
    pr.yHi = hi;
    pr.tMax = xf.fHi;
    st.panes.push_back(pr);
    addHit(st, P, HitId::Plot, static_cast<int>(st.panes.size()) - 1);

    const std::wstring chName = h->outCh >= 2 ? (ch == 0 ? L"L" : L"R") : L"出力";
    std::wstring title = wfmt(L"Hammerstein (%ls・%.1f dBFS・1〜%d 次)", chName.c_str(), h->levelDb, h->maxOrder);
    if (st.hammersteinRefining) title += L"・長いスイープで測り直しています…";
    drawPaneHeader(st, O, P, ki, title, true);
    r.fill(P, col::bgDeep);

    // 横軸 (基本の周波数)
    {
        struct Tick {
            double hz;
            const wchar_t* label;
            bool major;
        };
        static constexpr Tick ticks[] = {{20, L"20", true},     {50, L"50", false},    {100, L"100", true},    {200, L"200", false},
                                         {500, L"500", false},  {1000, L"1k", true},   {2000, L"2k", false},   {5000, L"5k", false},
                                         {10000, L"10k", true}, {20000, L"20k", false}};
        for (const auto& t : ticks) {
            if (t.hz > xf.fHi) continue;
            const float x = xf.x(t.hz);
            r.line(D2D1::Point2F(x, P.top), D2D1::Point2F(x, P.bottom), col::grid);
        }
        const float labelGap = 6.0f * s;
        std::vector<std::pair<float, float>> used;
        for (int pass = 0; pass < 2; ++pass) {
            for (const auto& t : ticks) {
                if ((pass == 0) != t.major || t.hz > xf.fHi) continue;
                const float x = xf.x(t.hz);
                const float half = r.textWidth(r.smC.Get(), t.label) * 0.5f;
                const bool clash = std::any_of(used.begin(), used.end(), [&](const auto& u) {
                    return x - half < u.second + labelGap && x + half > u.first - labelGap;
                });
                if (clash) continue;
                used.push_back({x - half, x + half});
                r.text(r.smC.Get(), t.label, D2D1::RectF(x - 24.0f * s, P.bottom + 2.0f * s, x + 24.0f * s, O.bottom), col::muted);
            }
        }
    }
    // 縦軸 (dB)
    {
        double step = 10.0;
        const int maxCount = std::max(2, static_cast<int>((P.bottom - P.top) / (30.0f * s)));
        const auto ticks = niceTicks(lo, hi, maxCount, step);
        for (double t : ticks) {
            const float y = xf.y(t);
            const bool zero = std::abs(t) < 1e-9;
            r.line(D2D1::Point2F(P.left, y), D2D1::Point2F(P.right, y), zero ? col::zero : col::grid, zero ? 1.4f : 1.0f);
            r.text(r.smR.Get(), tickText(t, step), D2D1::RectF(O.left, y - 9.0f * s, P.left - 6.0f * s, y + 9.0f * s), col::muted);
        }
    }

    r.rt->PushAxisAlignedClip(P, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    for (int k = h->maxOrder; k >= 1; --k) {
        const auto& db = hc.orderDb[k];
        Segments segs;
        std::vector<D2D1_POINT_2F> cur;
        float lastX = -1e9f;
        for (size_t i = 1; i < h->freqAxis.size() && i < db.size(); ++i) {
            const double f = h->freqAxis[i];
            if (f < kFreqMin * 0.9) continue;
            if (f > xf.fHi * 1.1) break;
            if (!std::isfinite(db[i])) {
                if (cur.size() >= 2) segs.push_back(cur);
                cur.clear();
                continue;
            }
            const float px = xf.x(f);
            const float py = xf.y(db[i]);
            if (!cur.empty() && px - lastX < 0.8f) continue;
            cur.push_back(D2D1::Point2F(px, py));
            lastX = px;
        }
        if (cur.size() >= 2) segs.push_back(cur);
        r.path(segs, hammersteinOrderColor(k), k == 1 ? 2.4f : 1.8f, 1.0f, false);
    }
    if (inRect(P, st.mouseX, st.mouseY) && st.dragParam < 0 && st.dragTop < 0) {
        const float mx2 = F(st.mouseX);
        r.line(D2D1::Point2F(mx2, P.top), D2D1::Point2F(mx2, P.bottom), col::muted, 1.0f, 0.7f, true);
    }
    r.rt->PopAxisAlignedClip();
    r.frame(P, col::border);

    std::vector<LegendItem> items;
    for (int k = 1; k <= h->maxOrder; ++k) items.push_back({wfmt(L"%d 次", k), hammersteinOrderColor(k), false});
    drawLegendItems(st, P, items, false, L"", 0.0f, true, true);

    if (inRect(P, st.mouseX, st.mouseY) && st.dragParam < 0 && st.dragTop < 0 && st.openCombo < 0) {
        const double fc = xf.xInv(F(st.mouseX));
        std::vector<std::wstring> rows;
        std::vector<uint32_t> colors;
        std::vector<bool> dashes;
        for (int k = 1; k <= h->maxOrder; ++k) {
            const double val = dsp_scope::valueAtFreq(h->freqAxis, hc.orderDb[k], fc);
            rows.push_back(wfmt(L"%d 次  %ls dB", k, fmtDb(val, L"%+8.2f").c_str()));
            colors.push_back(hammersteinOrderColor(k));
            dashes.push_back(false);
        }
        drawTipBox(st, area.right, area.bottom, fmtFreq(fc), rows, colors, dashes);
    }
}

// ---- ダイナミクス ----

inline void drawDynamics(AppState& st, const D2D1_RECT_F& area) {
    Renderer& r = st.render;
    const float s = r.scale;
    const auto d = st.dynamics;
    if (!drawGate(st, area, d != nullptr, d && d->ok, d ? d->error : std::string())) return;

    const D2D1_RECT_F A = contentArea(area, s);
    const float gap = 10.0f * s;
    const float W = A.right - A.left;
    const float H = A.bottom - A.top;
    const bool stereo = d->outCh >= 2;

    // 左: 静特性 (正方形)、右: 時間の応答
    const float headerH = 26.0f * s;
    const float axisB = 22.0f * s;
    const float axisL = 52.0f * s;
    const float maxSq = std::min((W - gap) * 0.45f, H - headerH - axisB);
    const float sq = std::max(60.0f * s, maxSq);
    const float leftW = sq + axisL + 10.0f * s;
    const D2D1_RECT_F Pstat = D2D1::RectF(A.left + axisL, A.top + headerH, A.left + axisL + sq, A.top + headerH + sq);
    const D2D1_RECT_F Rtime = D2D1::RectF(A.left + leftW + gap, A.top, A.right, A.bottom);

    // ---- 左: 静特性 ----
    if (Pstat.right - Pstat.left >= 50.0f * s && Pstat.bottom - Pstat.top >= 50.0f * s && !d->staticInDb.empty()) {
        double lo = -60.0, hi = 0.0;
        for (int c = 0; c < (stereo ? 2 : 1); ++c) {
            if (!d->ch[c].valid) continue;
            for (double v : d->ch[c].staticOutDb) {
                if (v > -100.0) {
                    lo = std::min(lo, std::floor(v / 10.0) * 10.0);
                    hi = std::max(hi, std::ceil(v / 10.0) * 10.0);
                }
            }
        }
        hi = std::clamp(hi, 0.0, 24.0);
        lo = std::clamp(lo, -80.0, -40.0);
        const std::wstring slopeStr =
            d->ch[0].valid && std::isfinite(d->ch[0].slopeHigh) ? wfmt(L"静特性 (傾き %.2f)", d->ch[0].slopeHigh) : L"静特性 (dBFS)";
        r.text(r.body.Get(), slopeStr, D2D1::RectF(A.left + 4.0f * s, A.top, Pstat.right, A.top + headerH), col::text);
        r.fill(Pstat, col::bgDeep);

        auto sx = [&](double v) { return Pstat.left + F((v - (-60.0)) / 60.0) * (Pstat.right - Pstat.left); };
        auto sy = [&](double v) { return Pstat.top + F((hi - v) / (hi - lo)) * (Pstat.bottom - Pstat.top); };

        for (double v = -60.0; v <= 0.0 + 1e-6; v += 15.0) {
            const float x = sx(v);
            r.line(D2D1::Point2F(x, Pstat.top), D2D1::Point2F(x, Pstat.bottom), col::grid);
            r.text(r.smC.Get(), wfmt(L"%.0f", v), D2D1::RectF(x - 18.0f * s, Pstat.bottom + 2.0f * s, x + 18.0f * s, Pstat.bottom + axisB), col::muted);
        }
        {
            double step = 10.0;
            const auto ticks = niceTicks(lo, hi, std::max(2, static_cast<int>(sq / (30.0f * s))), step);
            for (double v : ticks) {
                const float y = sy(v);
                const bool zero = std::abs(v) < 1e-6;
                r.line(D2D1::Point2F(Pstat.left, y), D2D1::Point2F(Pstat.right, y), zero ? col::zero : col::grid, zero ? 1.3f : 1.0f);
                r.text(r.smR.Get(), tickText(v, step), D2D1::RectF(A.left, y - 9.0f * s, Pstat.left - 5.0f * s, y + 9.0f * s), col::muted);
            }
        }

        r.rt->PushAxisAlignedClip(Pstat, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        // 傾き 1 の参照線 (破線)
        r.line(D2D1::Point2F(sx(-60.0), sy(-60.0)), D2D1::Point2F(sx(0.0), sy(0.0)), col::muted, 1.2f, 0.6f, true);
        for (int c = 0; c < (stereo ? 2 : 1); ++c) {
            if (!d->ch[c].valid) continue;
            Segments segs;
            std::vector<D2D1_POINT_2F> cur;
            for (size_t i = 0; i < d->staticInDb.size() && i < d->ch[c].staticOutDb.size(); ++i) {
                cur.push_back(D2D1::Point2F(sx(d->staticInDb[i]), sy(d->ch[c].staticOutDb[i])));
            }
            if (cur.size() >= 2) segs.push_back(cur);
            r.path(segs, c == 0 ? col::left : col::right, c == 0 ? 2.4f : 1.5f);
        }
        if (inRect(Pstat, st.mouseX, st.mouseY) && st.dragParam < 0 && st.dragTop < 0) {
            const float mx = F(st.mouseX);
            r.line(D2D1::Point2F(mx, Pstat.top), D2D1::Point2F(mx, Pstat.bottom), col::muted, 1.0f, 0.7f, true);
        }
        r.rt->PopAxisAlignedClip();
        r.frame(Pstat, col::border);

        if (inRect(Pstat, st.mouseX, st.mouseY) && st.dragParam < 0 && st.dragTop < 0 && st.openCombo < 0) {
            const double inDb = -60.0 + static_cast<double>(st.mouseX - Pstat.left) / static_cast<double>(Pstat.right - Pstat.left) * 60.0;
            const size_t idx = std::min(d->staticInDb.size() - 1, static_cast<size_t>(std::max(0.0, std::round(inDb - d->staticInDb.front()))));
            std::vector<std::wstring> rows;
            std::vector<uint32_t> colors;
            std::vector<bool> dashes;
            for (int c = 0; c < (stereo ? 2 : 1); ++c) {
                if (!d->ch[c].valid) continue;
                rows.push_back(wfmt(L"%-4ls %+6.2f dBFS", stereo ? (c == 0 ? L"L" : L"R") : L"出力", d->ch[c].staticOutDb[idx]));
                colors.push_back(c == 0 ? col::left : col::right);
                dashes.push_back(false);
            }
            if (!rows.empty()) drawTipBox(st, area.right, area.bottom, wfmt(L"入力 %.1f dBFS", d->staticInDb[idx]), rows, colors, dashes);
        }
    }

    // ---- 右: 時間の応答 ----
    if (Rtime.right - Rtime.left >= 80.0f * s && Rtime.bottom - Rtime.top >= 80.0f * s && !d->envTimeMs.empty()) {
        const float infoH = 20.0f * s;
        const D2D1_RECT_F Ptime =
            D2D1::RectF(Rtime.left + 52.0f * s, Rtime.top + headerH + infoH, Rtime.right - 10.0f * s, Rtime.bottom - axisB);
        if (Ptime.right - Ptime.left >= 40.0f * s && Ptime.bottom - Ptime.top >= 30.0f * s) {
            constexpr int ki = static_cast<int>(PaneKind::DynTime);
            AxisState& ax = st.axes[ki];
            double lo = -45.0, hi = 5.0;
            if (!ax.autoRange) {
                lo = ax.lo;
                hi = ax.hi;
            }
            ax.curLo = lo;
            ax.curHi = hi;

            const double tMax = std::max(1.0, d->envTimeMs.back());
            PaneXf xf;
            xf.r = Ptime;
            xf.freq = false;
            xf.tMax = tMax;
            xf.lo = lo;
            xf.hi = hi;

            PaneRect pr;
            pr.kind = PaneKind::DynTime;
            pr.plot = Ptime;
            pr.yLo = lo;
            pr.yHi = hi;
            pr.tMax = tMax;
            st.panes.push_back(pr);
            addHit(st, Ptime, HitId::Plot, static_cast<int>(st.panes.size()) - 1);

            drawPaneHeader(st, Rtime, Ptime, ki, L"時間の応答", true);
            auto fmtMs = [](double ms) { return std::isfinite(ms) ? wfmt(L"%.1f ms", ms) : std::wstring(L"---"); };
            const std::wstring arText =
                wfmt(L"アタック: %ls   リリース: %ls", fmtMs(d->ch[0].attackMs).c_str(), fmtMs(d->ch[0].releaseMs).c_str());
            r.text(r.sm.Get(), arText, D2D1::RectF(Ptime.left, Rtime.top + headerH, Ptime.right, Rtime.top + headerH + infoH), col::muted);
            r.fill(Ptime, col::bgDeep);

            {
                double step = 100.0;
                const auto ticks = niceTicks(0.0, tMax, std::max(2, static_cast<int>((Ptime.right - Ptime.left) / (80.0f * s))), step);
                for (double t : ticks) {
                    const float x = xf.x(t);
                    r.line(D2D1::Point2F(x, Ptime.top), D2D1::Point2F(x, Ptime.bottom), col::grid);
                    r.text(r.smC.Get(), tickText(t, step) + L" ms", D2D1::RectF(x - 28.0f * s, Ptime.bottom + 2.0f * s, x + 28.0f * s, Rtime.bottom), col::muted);
                }
            }
            {
                double step = 10.0;
                const auto ticks = niceTicks(lo, hi, std::max(2, static_cast<int>((Ptime.bottom - Ptime.top) / (30.0f * s))), step);
                for (double t : ticks) {
                    const float y = xf.y(t);
                    const bool zero = std::abs(t) < 1e-6;
                    r.line(D2D1::Point2F(Ptime.left, y), D2D1::Point2F(Ptime.right, y), zero ? col::zero : col::grid, zero ? 1.3f : 1.0f);
                    r.text(r.smR.Get(), tickText(t, step), D2D1::RectF(Rtime.left, y - 9.0f * s, Ptime.left - 5.0f * s, y + 9.0f * s), col::muted);
                }
            }

            auto drawEnv = [&](const std::vector<double>& env, uint32_t color, float width, float alpha, bool dashed) {
                Segments segs;
                std::vector<D2D1_POINT_2F> cur;
                float lastX = -1e9f;
                for (size_t i = 0; i < d->envTimeMs.size() && i < env.size(); ++i) {
                    const float px = xf.x(d->envTimeMs[i]);
                    if (!cur.empty() && px - lastX < 0.8f) continue;
                    cur.push_back(D2D1::Point2F(px, xf.y(env[i])));
                    lastX = px;
                }
                if (cur.size() >= 2) segs.push_back(cur);
                r.path(segs, color, width, alpha, dashed);
            };
            r.rt->PushAxisAlignedClip(Ptime, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            drawEnv(d->envInDb, col::muted, 1.4f, 0.55f, true);
            for (int c = 0; c < (stereo ? 2 : 1); ++c) {
                if (d->ch[c].valid) drawEnv(d->ch[c].envOutDb, c == 0 ? col::left : col::right, c == 0 ? 2.4f : 1.5f, 1.0f, false);
            }
            if (inRect(Ptime, st.mouseX, st.mouseY) && st.dragParam < 0 && st.dragTop < 0) {
                const float mx = F(st.mouseX);
                r.line(D2D1::Point2F(mx, Ptime.top), D2D1::Point2F(mx, Ptime.bottom), col::muted, 1.0f, 0.7f, true);
            }
            r.rt->PopAxisAlignedClip();
            r.frame(Ptime, col::border);

            if (inRect(Ptime, st.mouseX, st.mouseY) && st.dragParam < 0 && st.dragTop < 0 && st.openCombo < 0) {
                const double tMs = xf.xInv(F(st.mouseX));
                const auto it = std::lower_bound(d->envTimeMs.begin(), d->envTimeMs.end(), tMs);
                const size_t idx = std::min(d->envTimeMs.size() - 1, static_cast<size_t>(std::max<ptrdiff_t>(0, it - d->envTimeMs.begin())));
                std::vector<std::wstring> rows{wfmt(L"入力  %+6.2f dBFS", d->envInDb[idx])};
                std::vector<uint32_t> colors{col::muted};
                std::vector<bool> dashes{true};
                for (int c = 0; c < (stereo ? 2 : 1); ++c) {
                    if (!d->ch[c].valid) continue;
                    rows.push_back(wfmt(L"%-4ls %+6.2f dBFS", stereo ? (c == 0 ? L"L" : L"R") : L"出力", d->ch[c].envOutDb[idx]));
                    colors.push_back(c == 0 ? col::left : col::right);
                    dashes.push_back(false);
                }
                drawTipBox(st, area.right, area.bottom, wfmt(L"%.1f ms", d->envTimeMs[idx]), rows, colors, dashes);
            }
        }
    }
}
// ---- 起動チェック ----

inline uint32_t healthColor(dsp_scope::HealthStatus st) {
    switch (st) {
        case dsp_scope::HealthStatus::Pass: return col::pass;
        case dsp_scope::HealthStatus::Warn: return col::warn;
        case dsp_scope::HealthStatus::Fail: return col::error;
        case dsp_scope::HealthStatus::Skip: return col::faint;
    }
    return col::faint;
}

inline const wchar_t* healthLabel(dsp_scope::HealthStatus st) {
    switch (st) {
        case dsp_scope::HealthStatus::Pass: return L"合格";
        case dsp_scope::HealthStatus::Warn: return L"注意";
        case dsp_scope::HealthStatus::Fail: return L"不合格";
        case dsp_scope::HealthStatus::Skip: return L"対象外";
    }
    return L"対象外";
}

inline void drawStartup(AppState& st, const D2D1_RECT_F& area) {
    Renderer& r = st.render;
    const float s = r.scale;
    const D2D1_RECT_F A = contentArea(area, s);
    const float pad = 12.0f * s;

    // 上部: 件数のまとめ / 進行状況
    const float summaryH = 34.0f * s;
    const D2D1_RECT_F sumRc = D2D1::RectF(A.left, A.top, A.right, A.top + summaryH);
    r.fill(sumRc, col::strip);
    r.frame(sumRc, col::border);

    if (st.healthRunning) {
        const int total = std::max(1, st.healthTotal);
        const int done = std::clamp(st.healthDone, 0, total);
        const std::wstring cur = utf8ToWide(st.healthCurrentTitle);
        const std::wstring msg = cur.empty() ? wfmt(L"チェックしています… (%d / %d)", done, total)
                                             : wfmt(L"チェック中 (%d / %d): %ls", done, total, cur.c_str());
        const float barW = std::min(160.0f * s, (sumRc.right - sumRc.left) * 0.32f);
        const float barX = sumRc.right - pad - barW;
        const float barY = (sumRc.top + sumRc.bottom) * 0.5f - 4.0f * s;
        r.text(r.body.Get(), msg, D2D1::RectF(sumRc.left + pad, sumRc.top, barX - 10.0f * s, sumRc.bottom), col::text);
        r.fillRound(rectWH(barX, barY, barW, 8.0f * s), 4.0f * s, col::button);
        const float fillW = barW * F(done) / F(total);
        if (fillW > 1.0f) r.fillRound(rectWH(barX, barY, fillW, 8.0f * s), 4.0f * s, col::accent);
    } else if (st.health) {
        const auto& h = *st.health;
        float x = sumRc.left + pad;
        const float cy = (sumRc.top + sumRc.bottom) * 0.5f;
        auto drawCount = [&](uint32_t c, const wchar_t* label, int count) {
            r.circle(D2D1::Point2F(x + 5.0f * s, cy), 5.0f * s, c);
            x += 14.0f * s;
            const std::wstring t = wfmt(L"%ls %d", label, count);
            const float tw = r.textWidth(r.bodyBold.Get(), t) + 14.0f * s;
            r.text(r.bodyBold.Get(), t, D2D1::RectF(x, sumRc.top, x + tw, sumRc.bottom), c);
            x += tw;
        };
        drawCount(col::pass, L"合格", h.passCount);
        drawCount(col::warn, L"注意", h.warnCount);
        drawCount(col::error, L"不合格", h.failCount);
        if (h.skipCount > 0) drawCount(col::faint, L"対象外", h.skipCount);
    } else {
        r.text(r.body.Get(), L"上の「チェックを始める」を押すと、DLL の起動チェックを実行します。",
               D2D1::RectF(sumRc.left + pad, sumRc.top, sumRc.right - pad, sumRc.bottom), col::muted);
    }

    const float listTop = sumRc.bottom + 8.0f * s;
    const float listBottom = A.bottom;
    if (listBottom <= listTop + 20.0f * s) return;

    const D2D1_RECT_F listRc = D2D1::RectF(A.left, listTop, A.right, listBottom);
    addHit(st, listRc, HitId::HealthArea);
    r.fill(listRc, col::bgDeep);

    if (!st.health) {
        if (!st.healthRunning) {
            r.text(r.bodyWrap.Get(),
                   L"検査項目: 読み込み / 作成 (SR × ブロック長) / ブロック長の揺れ / 無音・非正規化数 / "
                   L"大きな入力 (+6, +20 dBFS) / リセット / 遅延の申告と実測 / チャンネル (1ch, 2ch) / パラメーター (ABI 2)",
                   D2D1::RectF(listRc.left + pad, listRc.top + pad, listRc.right - pad, listRc.bottom - pad), col::muted);
        }
        r.frame(listRc, col::border);
        return;
    }

    const auto& items = st.health->items;
    const float scrollBarSpace = 10.0f * s;
    const float rowW = (listRc.right - listRc.left) - scrollBarSpace;
    float maxTitleW = 0.0f;
    for (const auto& it : items) maxTitleW = std::max(maxTitleW, r.textWidth(r.body.Get(), utf8ToWide(it.title)));
    const float titleW = std::min(maxTitleW + 14.0f * s, rowW * 0.38f);
    const float badgeW = 60.0f * s;
    const float descX = listRc.left + 26.0f * s + titleW + badgeW + 8.0f * s;
    const float descW = std::max(80.0f * s, listRc.left + rowW - pad - descX);

    std::vector<float> rowHeights(items.size(), 36.0f * s);
    std::vector<std::wstring> descs(items.size());
    float totalH = 0.0f;
    for (size_t i = 0; i < items.size(); ++i) {
        descs[i] = utf8ToWide(items[i].detail);
        const float th = r.textHeight(r.bodyWrap.Get(), descs[i], descW);
        rowHeights[i] = std::max(36.0f * s, th + 16.0f * s);
        totalH += rowHeights[i];
    }

    st.healthViewH = listRc.bottom - listRc.top;
    st.healthContentH = totalH;
    const float maxScroll = std::max(0.0f, st.healthContentH - st.healthViewH);
    st.healthScroll = std::clamp(st.healthScroll, 0.0f, maxScroll);

    r.rt->PushAxisAlignedClip(listRc, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    float y = listRc.top - st.healthScroll;
    for (size_t i = 0; i < items.size(); ++i) {
        const float rh = rowHeights[i];
        if (y + rh >= listRc.top && y <= listRc.bottom) {
            if (i % 2 == 1) r.fill(D2D1::RectF(listRc.left, y, listRc.right, y + rh), col::strip, 0.55f);
            const uint32_t c = healthColor(items[i].status);
            r.circle(D2D1::Point2F(listRc.left + 14.0f * s, y + 18.0f * s), 5.0f * s, c);
            r.text(r.body.Get(), utf8ToWide(items[i].title),
                   D2D1::RectF(listRc.left + 26.0f * s, y + 4.0f * s, listRc.left + 26.0f * s + titleW, y + 32.0f * s),
                   col::text);
            r.text(r.bodyBold.Get(), healthLabel(items[i].status),
                   D2D1::RectF(listRc.left + 26.0f * s + titleW, y + 4.0f * s, listRc.left + 26.0f * s + titleW + badgeW, y + 32.0f * s),
                   c);
            r.text(r.bodyWrap.Get(), descs[i], D2D1::RectF(descX, y + 8.0f * s, descX + descW, y + rh - 4.0f * s), col::muted);
            r.line(D2D1::Point2F(listRc.left, y + rh - 0.5f), D2D1::Point2F(listRc.right, y + rh - 0.5f), col::grid);
        }
        y += rh;
    }
    if (maxScroll > 0.0f) {
        const float trackH = st.healthViewH - 8.0f * s;
        const float thumbH = std::max(24.0f * s, trackH * st.healthViewH / st.healthContentH);
        const float ty = listRc.top + 4.0f * s + (trackH - thumbH) * (st.healthScroll / maxScroll);
        r.fillRound(rectWH(listRc.right - 6.0f * s, ty, 3.0f * s, thumbH), 1.5f * s, col::muted);
    }
    r.rt->PopAxisAlignedClip();
    r.frame(listRc, col::border);
}

// 全体を描く。拡大率 scale は GetDpiForWindow / 96
inline void paintContent(AppState& st, float W, float H) {
    Renderer& r = st.render;
    const float s = r.scale;
    st.hits.clear();
    st.panes.clear();
    st.gonioRect = D2D1_RECT_F{};
    st.corrRect = D2D1_RECT_F{};
    r.rt->Clear(D2D1::ColorF(col::bg, 1.0f));

    float y = drawTabs(st, W);
    y = drawToolbar(st, W, y);
    r.line(D2D1::Point2F(0, y - 0.5f), D2D1::Point2F(W, y - 0.5f), col::border);

    const float statusH = 26.0f * s;
    const float paramsW = W < 640.0f * s ? 200.0f * s : 240.0f * s;
    const D2D1_RECT_F plots = D2D1::RectF(0, y, W - paramsW, H - statusH);
    const D2D1_RECT_F params = D2D1::RectF(W - paramsW, y, W, H - statusH);

    r.rt->PushAxisAlignedClip(plots, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    switch (st.mode) {
        case Mode::Linear: drawLinear(st, plots); break;
        case Mode::Harmonic: drawHarmonic(st, plots); break;
        case Mode::Imd: drawImd(st, plots); break;
        case Mode::Hammerstein: drawHammerstein(st, plots); break;
        case Mode::Scope: drawScope(st, plots); break;
        case Mode::Dynamics: drawDynamics(st, plots); break;
        case Mode::Startup: drawStartup(st, plots); break;
        default: drawPlaceholder(st, plots); break;
    }
    r.rt->PopAxisAlignedClip();
    drawParams(st, params);
    drawStatus(st, D2D1::RectF(0, H - statusH, W, H));
    drawComboPopup(st, W, H);
}

}  // namespace scope
