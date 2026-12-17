// 変数、ウォッチ、レジスタの木。開いた所だけを読み、止まるたびに同じ名前の道筋で開き直す (ウィンドウなし)
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "core/json.h"
#include "dap/debugger.h"
#include "ui/list_view.h"

namespace app {

struct DebugNode {
    enum class Kind { Scope, Watches, Watch, Variable } kind = Kind::Variable;
    std::string name, value, type, error;  // Scope の name は dap::Scope のもの (Locals など)
    std::string path;                      // 根からの名前の道筋。開いているか、値が変わったかの目印
    int reference = 0;                     // 0 でなければ中を開ける
    int owner = 0;                         // 入れ物の reference。値の書き換えに使う
    unsigned epoch = 0;                    // reference がいつのものか
    unsigned asked = 0;                    // 中をいつ読みに行ったか
    bool changed = false;
    std::vector<std::unique_ptr<DebugNode>> children;
};

class DebugTree {
public:
    DebugTree();

    // 枠の中身を読み直す。前のものは届くまで残す (ステップのたびにちらつかないように)
    void show(dap::Debugger& session, int frameId, std::string frameKey);
    void nextStop();    // 止まった。「前回から変わった」の前回を今までの値にする
    void refresh();     // 値を書き換えた後
    void running();     // 動き出した。届いていない応答は捨てる
    void end();         // ウォッチの式だけを残す

    int count() const { return static_cast<int>(rows_.size()); }
    ui::Row row(int index) const;
    const DebugNode* node(int index) const;
    std::string fullText(int index) const;  // 「名前 = 値  型」を省略なしで
    int indexOf(const std::string& path) const;
    bool live(const DebugNode& n) const { return session_ && !paused_ && n.epoch == epoch_; }
    void toggle(int index, bool open);
    bool expand(const std::string& name);  // テスト用: その名前の見出しか変数を開く

    const std::vector<std::string>& watches() const { return watches_; }
    void setWatches(std::vector<std::string> list);  // 止まっていれば評価する
    int watchIndex(const DebugNode& n) const;        // ウォッチの式の行でなければ -1
    bool registersOpen() const { return open_.contains("Registers"); }
    void openRegisters(bool open);

    json::Value variablesState() const;
    json::Value watchesState() const;

    std::function<void()> changed;  // 行が変わった

private:
    struct Flat {
        DebugNode* node;
        int depth;
    };
    DebugNode* root(const std::string& name) const;
    DebugNode* find(const std::string& path) const;
    void reload();
    void scopes(const std::vector<dap::Scope>& list);
    void load(DebugNode& n);
    void assign(DebugNode& parent, std::vector<dap::Variable> list);
    void evaluate(DebugNode& n);
    void buildWatches();
    void store(DebugNode& n, dap::Variable v);
    void rebuild();

    dap::Debugger* session_ = nullptr;
    int frame_ = 0;
    std::string frameKey_;
    unsigned epoch_ = 1;
    bool paused_ = true;  // 動いている間
    std::vector<std::unique_ptr<DebugNode>> roots_;
    std::vector<Flat> rows_;
    std::set<std::string> open_;
    std::set<std::string> autoOpened_;
    std::vector<std::string> watches_;
    std::map<std::string, std::string> last_, now_;  // 枠と道筋 → 値
};

}  // namespace app
