// 左のファイルのツリー。フォルダの中身は裏で読み、開いているものだけを保つ
#pragma once
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "app/git_core.h"
#include "core/json.h"
#include "core/post.h"
#include "editor/worker.h"
#include "ui/controls.h"

namespace app {

class TreeView {
public:
    struct Host {
        core::Post post;
        std::function<void(const std::filesystem::path&)> open;
        std::function<void(const std::string&)> fail;  // 画面に出す理由
        // 開いているファイルの名前を変える前と後。before が false なら、やめる
        std::function<bool(const std::filesystem::path&)> beforeMove;
        std::function<void(const std::filesystem::path& from, const std::filesystem::path& to)> moved;
        std::function<void(ui::FileKind, bool)> fileColorMenu;  // bool: true なら既定に戻す
    };
    TreeView(HWND parent, std::filesystem::path root, Host host);
    ~TreeView();

    ui::ListView& list() { return list_; }
    void reveal(const std::filesystem::path& file);  // 途中のフォルダを開いて選ぶ
    void filesChanged(const std::vector<std::filesystem::path>& paths);
    // Git の変更を色と印で出す。フォルダーには中の変更をまとめて出す
    void setGitMarks(const std::filesystem::path& repoRoot, const std::vector<GitEntry>& entries);
    void newItem(bool folder, const std::filesystem::path& dir = {});  // dir を省くと、選んでいる場所に作る
    std::optional<std::filesystem::path> dropDirAt(POINT client) const;
    std::optional<std::filesystem::path> dropDirForRow(int row) const;
    void updateDropHighlight(POINT client, bool accept);
    void setDropHighlightForDir(const std::filesystem::path& dir);
    void clearDropHighlight();
    int dropHighlight() const { return list_.dropHighlight(); }
    void dropFiles(const std::vector<std::filesystem::path>& paths, const std::filesystem::path& dir, bool move);
    json::Value save() const;
    void restore(const json::Value& v);
    json::Value testState() const;
    json::Value testMarks() const;  // 見えている行の名前 → Git の印

private:
    struct Entry {
        std::wstring name;
        bool dir = false;
    };
    struct Node {
        std::wstring name;
        std::filesystem::path path;
        Node* parent = nullptr;
        bool dir = false, ignored = false, open = false, loaded = false;
        int depth = -1;
        std::vector<std::unique_ptr<Node>> children;
    };
    static std::vector<Entry> read(const std::filesystem::path& dir);
    void load(const Node& dir);
    void apply(const std::filesystem::path& dir, std::vector<Entry> entries);
    Node* nodeAt(const std::filesystem::path& p);  // 読んである範囲から探す
    void rebuild();
    std::filesystem::path selectedPath() const;
    ui::Row row(int index) const;
    void toggle(Node& n, bool open);
    void menu(int index, POINT screen);
    std::filesystem::path selectedDir() const;
    void rename(const std::filesystem::path& p);
    void remove(const std::filesystem::path& p, bool dir);
    void showInExplorer(const std::filesystem::path& p);
    void startDrag(int index);

    Host host_;
    ui::ListView list_;
    Node root_;
    std::vector<Node*> rows_;
    std::vector<std::filesystem::path> paths_;  // rows_ と同じ並び。行が消えた後でも、選んでいたものが分かるように
    std::filesystem::path pending_;     // 読み終わったら選ぶもの
    std::set<std::wstring> wantOpen_;   // 前回開いていたフォルダのうち、まだ読んでいないもの
    std::map<std::wstring, char> marks_;  // core::pathKey → gitMark。フォルダーは中の変更から決める
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::unique_ptr<editor::Worker> worker_ = std::make_unique<editor::Worker>();
};

}  // namespace app
