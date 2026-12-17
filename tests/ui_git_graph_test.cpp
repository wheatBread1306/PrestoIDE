// U7: Git 履歴グラフの列・線・色計算 (ウィンドウなし)
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include <algorithm>

#include "app/git_graph.cpp"

namespace {

app::GitCommit makeCommit(std::string hash, std::vector<std::string> parents) {
    app::GitCommit c;
    c.hash = std::move(hash);
    c.parents = std::move(parents);
    return c;
}

bool hasEdge(const std::vector<app::GraphEdge>& edges, int from, int to) {
    return std::ranges::any_of(edges, [&](const app::GraphEdge& e) { return e.from == from && e.to == to; });
}

}  // namespace

TEST_CASE("一直線") {
    app::GitGraph g;
    g.append({makeCommit("c3", {"c2"}), makeCommit("c2", {"c1"}), makeCommit("c1", {})});
    REQUIRE(g.rows().size() == 3);
    CHECK(g.maxColumns() == 1);
    for (const auto& r : g.rows()) {
        CHECK(r.column == 0);
        CHECK(r.color == 0);
        CHECK(r.pass.empty());
    }
    CHECK(g.rows()[0].in.empty());
    CHECK(hasEdge(g.rows()[0].out, 0, 0));
    CHECK(hasEdge(g.rows()[1].in, 0, 0));
    CHECK(hasEdge(g.rows()[1].out, 0, 0));
    CHECK(hasEdge(g.rows()[2].in, 0, 0));
    CHECK(g.rows()[2].out.empty());
}

TEST_CASE("分岐とマージ") {
    // M (親: A, B) -> B (親: Base) -> A (親: Base) -> Base ()
    app::GitGraph g;
    g.append({
        makeCommit("M", {"A", "B"}),
        makeCommit("B", {"Base"}),
        makeCommit("A", {"Base"}),
        makeCommit("Base", {}),
    });
    REQUIRE(g.rows().size() == 4);
    CHECK(g.maxColumns() == 2);

    // M は列 0、A は列 0 へ、B は列 1 へ分岐
    CHECK(g.rows()[0].column == 0);
    CHECK(hasEdge(g.rows()[0].out, 0, 0));
    CHECK(hasEdge(g.rows()[0].out, 0, 1));

    // B は列 1、列 0 (A) は通り抜け
    CHECK(g.rows()[1].column == 1);
    CHECK(g.rows()[1].color != g.rows()[0].color);
    CHECK(hasEdge(g.rows()[1].pass, 0, 0));
    CHECK(hasEdge(g.rows()[1].in, 1, 1));
    CHECK(hasEdge(g.rows()[1].out, 1, 1));

    // A は列 0、Base が列 1 で待っているので列 0 に合流して戻す
    CHECK(g.rows()[2].column == 0);
    CHECK(hasEdge(g.rows()[2].in, 0, 0));
    CHECK(hasEdge(g.rows()[2].in, 1, 1));
    CHECK(hasEdge(g.rows()[2].out, 0, 0));
    CHECK(hasEdge(g.rows()[2].out, 1, 0));

    // Base は列 0 に収束して根で終わる
    CHECK(g.rows()[3].column == 0);
    CHECK(hasEdge(g.rows()[3].in, 0, 0));
    CHECK(g.rows()[3].out.empty());
}

TEST_CASE("octopus マージ") {
    app::GitGraph g;
    g.append({
        makeCommit("M", {"P1", "P2", "P3"}),
        makeCommit("P3", {"R"}),
        makeCommit("P2", {"R"}),
        makeCommit("P1", {"R"}),
        makeCommit("R", {}),
    });
    REQUIRE(g.rows().size() == 5);
    CHECK(g.maxColumns() == 3);
    CHECK(g.rows()[0].out.size() == 3);
    CHECK(hasEdge(g.rows()[0].out, 0, 0));
    CHECK(hasEdge(g.rows()[0].out, 0, 1));
    CHECK(hasEdge(g.rows()[0].out, 0, 2));
    CHECK(g.rows()[4].column == 0);
    CHECK(g.rows()[4].out.empty());
}

TEST_CASE("複数の根") {
    app::GitGraph g;
    g.append({
        makeCommit("a2", {"a1"}),
        makeCommit("a1", {}),
        makeCommit("b2", {"b1"}),
        makeCommit("b1", {}),
    });
    REQUIRE(g.rows().size() == 4);
    CHECK(g.maxColumns() == 1);
    CHECK(g.rows()[1].out.empty());
    CHECK(g.rows()[2].in.empty());
    CHECK(g.rows()[2].color != g.rows()[0].color);
    CHECK(g.rows()[3].out.empty());
}

TEST_CASE("まだ読んでいない親と継ぎ足し") {
    std::vector<app::GitCommit> all;
    for (int i = 0; i < 10; ++i) {
        std::vector<std::string> parents;
        if (i < 9) parents.push_back("c" + std::to_string(i + 1));
        if (i == 1) parents.push_back("c5");  // 継ぎ目をまたぐ分岐
        all.push_back(makeCommit("c" + std::to_string(i), std::move(parents)));
    }

    app::GitGraph whole;
    whole.append(all);

    app::GitGraph chunked;
    chunked.append(std::vector<app::GitCommit>(all.begin(), all.begin() + 4));
    // まだ読んでいない親へ向かう線が下端へ出ている
    REQUIRE(chunked.rows().size() == 4);
    CHECK_FALSE(chunked.rows().back().out.empty());

    chunked.append(std::vector<app::GitCommit>(all.begin() + 4, all.end()));
    REQUIRE(chunked.rows().size() == whole.rows().size());
    CHECK(chunked.maxColumns() == whole.maxColumns());
    for (size_t i = 0; i < whole.rows().size(); ++i) {
        CHECK(chunked.rows()[i].column == whole.rows()[i].column);
        CHECK(chunked.rows()[i].color == whole.rows()[i].color);
        CHECK(chunked.rows()[i].in.size() == whole.rows()[i].in.size());
        CHECK(chunked.rows()[i].out.size() == whole.rows()[i].out.size());
        CHECK(chunked.rows()[i].pass.size() == whole.rows()[i].pass.size());
    }
}
