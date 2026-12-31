// probe の engine 側のサブコマンド (errors / build / run / asm / 要約)
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "asm/asm_view.h"
#include "core/i18n.h"
#include "core/post.h"
#include "core/process.h"
#include "core/text.h"
#include "project/project.h"

namespace fs = std::filesystem;

void restoreConsoleCodePage();  // main.cpp

namespace {

using Clock = std::chrono::steady_clock;
using project::Severity;
using project::State;

constexpr int kOk = 0;
constexpr int kBuildError = 1;
constexpr int kUsage = 2;
// 大きなビルドは長くかかるので、実質は待ち続ける (止めたいときは Ctrl+C)
constexpr auto kForever = std::chrono::hours(24);

void print(std::FILE* to, std::string_view s) { std::fwrite(s.data(), 1, s.size(), to); }

int fail(std::string_view message) {
    print(stderr, std::string(message) + "\n");
    return kUsage;
}

double seconds(Clock::duration d) { return std::chrono::duration<double>(d).count(); }

bool sameName(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

// root の中なら相対パス、外ならそのまま。lexically_relative は大文字小文字を区別するので使わない
std::string displayPath(const fs::path& file, const fs::path& root) {
    const fs::path f = file.lexically_normal();
    const fs::path r = root.lexically_normal();
    auto fi = f.begin();
    for (const fs::path& part : r) {
        if (part.empty()) continue;  // 末尾の区切り
        if (fi == f.end() || !sameName(fi->native(), part.native())) return core::pathUtf8(f);
        ++fi;
    }
    fs::path rel;
    for (; fi != f.end(); ++fi) rel /= *fi;
    return core::pathUtf8(rel.empty() ? f : rel);
}

std::string formatDiagnostic(const project::Diagnostic& d, const fs::path& root) {
    std::string s;
    if (!d.file.empty()) {
        s = displayPath(d.file, root);
        if (d.line > 0) {
            s += ":" + std::to_string(d.line);
            if (d.col > 0) s += ":" + std::to_string(d.col);
        }
        s += ": ";
    }
    s += d.severity == Severity::Error ? "error" : "warning";
    if (!d.code.empty()) s += " " + d.code;
    s += ": ";
    // 1 件 1 行の約束を守る
    for (const char c : d.message) {
        if (c != '\r') s += c == '\n' ? ' ' : c;
    }
    return s + "\n";
}

size_t count(const std::vector<project::Diagnostic>& all, Severity severity) {
    return static_cast<size_t>(
        std::ranges::count_if(all, [&](const project::Diagnostic& d) { return d.severity == severity; }));
}

// エラー、警告の順。Note は出さない
void printDiagnostics(std::FILE* to, const std::vector<project::Diagnostic>& all, const fs::path& root) {
    for (const Severity severity : {Severity::Error, Severity::Warning}) {
        for (const auto& d : all) {
            if (d.severity == severity) print(to, formatDiagnostic(d, root));
        }
    }
}

std::string countLine(const std::vector<project::Diagnostic>& all) {
    return core::trf("エラー {}、警告 {}", count(all, Severity::Error), count(all, Severity::Warning));
}

// Project を開いて、コールバックをこのスレッドで待つ
class Session {
public:
    // false なら開けない (理由は出力済み)
    bool open(const fs::path& path, std::function<void(project::OutputKind, std::string)> onOutput = {}) {
        std::error_code ec;
        fs::path absolute = fs::absolute(path, ec);
        // 補完で付いた末尾の区切りを除く (フォルダ名が空に見えるのを防ぐ)
        if (!absolute.has_filename()) absolute = absolute.parent_path();
        if (ec || !fs::exists(absolute, ec)) {
            fail(core::trf("見つかりません: {}", core::pathUtf8(path)));
            return false;
        }
        project::Events events;
        events.onState = [](State) {};
        events.onOutput = onOutput ? std::move(onOutput) : [](project::OutputKind, std::string) {};
        project_ = project::Project::open(absolute, queue_.poster(), std::move(events));
        if (!project_) {
            fail(core::trf("開けません: {}", core::pathUtf8(absolute)));
            return false;
        }
        return true;
    }

    // Ready なら true。前回の結果での Ready のこともあるので、targets() はビルドの後に読む
    bool waitReady() {
        wait([&] { return project_->state() == State::Ready || project_->state() == State::Failed; });
        return project_->state() == State::Ready;
    }

    project::BuildResult build(const std::string& target) {
        std::optional<project::BuildResult> result;
        project_->build(target, [&](project::BuildResult r) { result = std::move(r); });
        wait([&] { return result.has_value(); });
        return std::move(*result);
    }

    asmview::Result generate(const fs::path& source) {
        std::optional<asmview::Result> result;
        asmview::Generator generator(*project_, queue_.poster());
        generator.generate(source, [&](asmview::Result r) { result = std::move(r); });
        wait([&] { return result.has_value(); });
        return std::move(*result);
    }

    int reportProblems() const {
        std::fflush(stdout);
        for (const auto& p : project_->problems()) {
            for (const std::string* line : {&p.title, &p.detail, &p.fix}) {
                if (!line->empty()) print(stderr, *line + "\n");
            }
        }
        if (project_->problems().empty()) print(stderr, std::string(core::tr("プロジェクトを準備できませんでした")) + "\n");
        return kUsage;
    }

    project::Project& project() { return *project_; }

private:
    template <class Pred>
    void wait(Pred done) {
        if (!queue_.runUntil(done, kForever)) throw std::runtime_error(core::tr("時間切れ"));
    }

    // project_ より長生きさせる (宣言の順)
    core::EventQueue queue_;
    std::unique_ptr<project::Project> project_;
};

int errorsCommand(const fs::path& path) {
    Session s;
    if (!s.open(path)) return kUsage;
    s.waitReady();
    // Failed でも build は構成をやり直し、だめなら構成のエラーを診断として返す
    const project::BuildResult r = s.build({});
    if (s.project().state() == State::Failed &&
        std::ranges::none_of(r.diagnostics, [](const project::Diagnostic& d) {
            return d.severity == Severity::Error && d.code == "CMake";
        })) {
        return s.reportProblems();
    }
    printDiagnostics(stdout, r.diagnostics, s.project().root());
    print(stdout, countLine(r.diagnostics) + "\n");
    return r.ok && count(r.diagnostics, Severity::Error) == 0 ? kOk : kBuildError;
}

int buildCommand(const fs::path& path, const std::string& target) {
    Session s;
    const auto stream = [](project::OutputKind, std::string text) {
        print(stdout, text);
        std::fflush(stdout);
    };
    if (!s.open(path, stream)) return kUsage;
    if (!s.waitReady()) return s.reportProblems();
    const project::BuildResult r = s.build(target);
    if (s.project().state() == State::Failed) return s.reportProblems();
    return r.ok ? kOk : kBuildError;
}

struct HandleCloser {
    void operator()(HANDLE h) const { CloseHandle(h); }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

// Ctrl+C は動かしているプログラムに任せ、probe はその終了コードを返すために残る
BOOL WINAPI leaveCtrlToChild(DWORD event) { return event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT; }

// core::Process は標準入出力をパイプにするので、ここだけ自前で起動して自分のものを引き継がせる
int runInherited(const project::LaunchSpec& spec) {
    std::fflush(stdout);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    HANDLE* const slots[] = {&si.StartupInfo.hStdInput, &si.StartupInfo.hStdOutput, &si.StartupInfo.hStdError};
    const DWORD ids[] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    std::vector<UniqueHandle> owned;
    std::vector<HANDLE> inherited;
    for (size_t i = 0; i < std::size(ids); ++i) {
        const HANDLE mine = GetStdHandle(ids[i]);
        HANDLE copy = nullptr;
        if (!mine || mine == INVALID_HANDLE_VALUE ||
            !DuplicateHandle(GetCurrentProcess(), mine, GetCurrentProcess(), &copy, 0, TRUE, DUPLICATE_SAME_ACCESS)) {
            continue;
        }
        owned.emplace_back(copy);
        inherited.push_back(copy);
        *slots[i] = copy;
    }

    std::vector<std::byte> attributes;
    if (!inherited.empty()) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        attributes.resize(size);
        const auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) return fail(core::tr("起動の準備に失敗しました"));
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
                                       inherited.size() * sizeof(HANDLE), nullptr, nullptr)) {
            DeleteProcThreadAttributeList(list);
            return fail(core::tr("起動の準備に失敗しました"));
        }
        si.lpAttributeList = list;
    }

    auto command = core::createCommand(spec.exe, spec.args);
    if (!command) return fail(core::tr("バッチファイルの引数に改行や NUL は使えません"));
    // バッチは cmd を挟むので、無いことに CreateProcess が気付かない
    if (command->application != spec.exe && GetFileAttributesW(spec.exe.c_str()) == INVALID_FILE_ATTRIBUTES)
        return fail(core::trf("起動できません (エラー {}): {}", ERROR_FILE_NOT_FOUND, core::pathUtf8(spec.exe)));
    std::wstring environment = core::environmentBlock(spec.env);
    SetConsoleCtrlHandler(leaveCtrlToChild, TRUE);
    PROCESS_INFORMATION pi{};
    // Job に入れる前に孫を作られないよう、止めた状態で起動する
    const BOOL started = CreateProcessW(
        command->application.c_str(), command->commandLine.data(), nullptr, nullptr, !inherited.empty(),
        CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT, environment.data(),
        spec.cwd.empty() ? nullptr : spec.cwd.c_str(), &si.StartupInfo, &pi);
    const DWORD error = GetLastError();
    if (si.lpAttributeList) DeleteProcThreadAttributeList(si.lpAttributeList);
    if (!started) {
        return fail(core::trf("起動できません (エラー {}): {}", error, core::pathUtf8(spec.exe)));
    }
    const UniqueHandle process(pi.hProcess);
    const UniqueHandle thread(pi.hThread);
    owned.clear();  // 読み手が「書き手が全部閉じた」と分かるように、写しは持ち続けない
    if (!core::assignToJob(pi.hProcess)) print(stderr, std::string(core::tr("注意: 動かしたプログラムを Job に入れられませんでした")) + "\n");
    // 直接動かしたときと同じコードページで動かす (CP932 で出すプログラムが化けないように)。
    // 入力側は変えていない。この後 probe は何も出さないので、UTF-8 には切り替え直さない
    restoreConsoleCodePage();
    ResumeThread(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    return static_cast<int>(code);
}

int runCommand(const fs::path& path, const std::string& target) {
    std::optional<project::LaunchSpec> spec;
    {
        Session s;
        if (!s.open(path)) return kUsage;
        if (!s.waitReady()) return s.reportProblems();
        const project::BuildResult r = s.build(target);
        if (s.project().state() == State::Failed) return s.reportProblems();
        spec = s.project().launchSpec(target);
        if (!spec) {
            std::string runnable;
            for (const auto& t : s.project().targets()) {
                if (t.runnable) runnable += " " + t.name;
            }
            return fail(core::trf("動かせるターゲットではありません: {}\n動かせるもの:{}", target, runnable));
        }
        if (!r.ok) {
            // 標準出力は動かすプログラムのものなので、ビルドのエラーは標準エラーへ
            printDiagnostics(stderr, r.diagnostics, s.project().root());
            print(stderr, countLine(r.diagnostics) + "\n");
            return kBuildError;
        }
    }  // 動かしている間は、監視や作業用スレッドを残さない
    return runInherited(*spec);
}

int asmCommand(const fs::path& path, const fs::path& source) {
    Session s;
    if (!s.open(path)) return kUsage;
    std::error_code ec;
    fs::path file = fs::absolute(source, ec);
    // 今のフォルダに無ければ、プロジェクトからの相対とみなす
    if (!fs::exists(file, ec)) file = s.project().root() / source;
    if (!fs::exists(file, ec)) return fail(core::trf("ソースが見つかりません: {}", core::pathUtf8(source)));
    if (!s.waitReady()) return s.reportProblems();

    const asmview::Result r = s.generate(file.lexically_normal());
    if (!r.ok) {
        printDiagnostics(stderr, r.errors, s.project().root());
        if (!r.message.empty()) print(stderr, r.message + "\n");
        return count(r.errors, Severity::Error) ? kBuildError : kUsage;
    }
    if (r.ltoRemoved)
        print(stdout, std::string(core::tr("注意: /GL (リンク時の最適化) を外して生成しました。最終的な exe とは異なることがあります")) + "\n");
    for (const asmview::Line& line : r.lines) {
        char number[16] = "     ";
        if (line.sourceLine > 0) std::snprintf(number, sizeof(number), "%5d", line.sourceLine);
        print(stdout, std::string(number) + " | " + line.text + "\n");
    }
    return kOk;
}

std::string decimal(double value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.2f", value);
    return text;
}

void printTools(project::Project& p) {
    print(stdout, std::string(core::tr("道具:")) + "\n");
    const core::Environment env = p.environment();
    const project::Config* active = p.activeConfig();
    const auto tc = active ? active->toolchain : project::Toolchain::Msvc;
    std::vector<std::vector<std::wstring>> tools;  // 1 つの道具の、あり得るファイル名
    if (tc == project::Toolchain::Emscripten) {
        tools = {{L"em++.exe", L"em++.bat"}, {L"node.exe"}};
    } else if (tc == project::Toolchain::ClangCl) {
        tools = {{L"clang-cl.exe"}, {L"cl.exe"}};
    } else {
        tools = {{L"cl.exe"}};
    }
    tools.insert(tools.end(), {{L"cmake.exe"}, {L"ninja.exe"}, {L"clangd.exe"}});
    for (const auto& names : tools) {
        fs::path found;
        for (const auto& name : names) {
            if (found.empty()) found = core::findOnPath(env, name);
        }
        print(stdout, "  " + core::pathUtf8(fs::path(names.front()).stem()) + ": " +
                          (found.empty() ? std::string(core::tr("見つかりません")) : core::pathUtf8(found)) + "\n");
    }
}

}  // namespace

int engineSummary(const fs::path& path) {
    const auto start = Clock::now();
    Session s;
    if (!s.open(path)) return kUsage;
    if (!s.waitReady()) return s.reportProblems();
    const auto ready = Clock::now();
    const project::BuildResult r = s.build({});
    const auto built = Clock::now();
    project::Project& p = s.project();
    if (p.state() == State::Failed) return s.reportProblems();

    print(stdout, core::trf("フォルダ: {}\n", core::pathUtf8(p.root())));
    printTools(p);
    print(stdout, std::string(core::tr("構成:")) + "\n");
    const project::Config* active = p.activeConfig();
    const auto toolchainName = [](project::Toolchain t) {
        switch (t) {
            case project::Toolchain::Msvc: return " MSVC";
            case project::Toolchain::ClangCl: return " LLVM";
            case project::Toolchain::Emscripten: return " Emscripten";
        }
        return "";
    };
    for (const auto& c : p.configs()) {
        const bool isActive = active && active->id == c.id;
        print(stdout, std::string(isActive ? "* " : "  ") + c.name + (c.name == c.id ? "" : " [" + c.id + "]") +
                          toolchainName(c.toolchain) +
                          (c.release ? std::string(" ") + core::tr("最適化あり") : "") + " " + core::pathUtf8(c.buildDir) + "\n");
    }
    print(stdout, std::string(core::tr("ターゲット:")) + "\n");
    for (const auto& t : p.targets()) {
        print(stdout, "  " + t.name + " " + t.type + (t.runnable ? std::string(" ") + core::tr("実行できる") : "") +
                          (t.artifact.empty() ? "" : " " + core::pathUtf8(t.artifact)) + "\n");
    }
    print(stdout, core::trf("時間: Ready まで {} 秒、ビルド {} 秒\n", decimal(seconds(ready - start)), decimal(seconds(built - ready))));
    print(stdout, std::string(r.ok ? core::tr("ビルド成功") : core::tr("ビルド失敗")) + ": " + countLine(r.diagnostics) + "\n");
    return r.ok ? kOk : kBuildError;
}

std::optional<int> engineMain(const std::string& cmd, const std::vector<std::wstring>& args) {
    const size_t n = args.size();
    if (cmd == "errors") {
        return n == 1 ? errorsCommand(args[0]) : fail(core::tr("使い方: probe errors <パス>"));
    }
    if (cmd == "build") {
        return n == 1 || n == 2 ? buildCommand(args[0], n == 2 ? core::toUtf8(args[1]) : std::string())
                                : fail(core::tr("使い方: probe build <パス> [ターゲット]"));
    }
    if (cmd == "run") {
        return n == 2 ? runCommand(args[0], core::toUtf8(args[1])) : fail(core::tr("使い方: probe run <パス> <ターゲット>"));
    }
    if (cmd == "asm") {
        return n == 2 ? asmCommand(args[0], args[1]) : fail(core::tr("使い方: probe asm <パス> <ソース>"));
    }
    return std::nullopt;
}
