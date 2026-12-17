// cleanup.{h,cpp} の単体テスト。本物の dataDir には一切触れず、一時フォルダだけを使う
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/files.h"
#include "core/text.h"
#include "project/cleanup.h"

namespace fs = std::filesystem;

namespace {

void writeBytes(const fs::path& p, std::string_view data) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream(p, std::ios::binary) << data;
}

void writeCache(const fs::path& dir, const fs::path& source) {
    std::string home = core::pathUtf8(source);
    std::replace(home.begin(), home.end(), '\\', '/');
    writeBytes(dir / L"CMakeCache.txt", "# cache\nCMAKE_HOME_DIRECTORY:INTERNAL=" + home + "\n");
}

// 管理者権限なしで NTFS ジャンクションを作る
bool createJunction(const fs::path& link, const fs::path& target) {
    std::error_code ec;
    fs::create_directories(link, ec);
    HANDLE h = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    const std::wstring printName = fs::absolute(target).lexically_normal().make_preferred().wstring();
    const std::wstring substName = L"\\??\\" + printName;
    const size_t substBytes = substName.size() * sizeof(wchar_t);
    const size_t printBytes = printName.size() * sizeof(wchar_t);
    const size_t pathBytes = substBytes + sizeof(wchar_t) + printBytes + sizeof(wchar_t);
    const size_t total = 8 + 8 + pathBytes;  // ヘッダ 8 + MountPointHeader 8 + PathBuffer

    std::vector<uint8_t> buf(total, 0);
    const DWORD tag = IO_REPARSE_TAG_MOUNT_POINT;
    const WORD dataLen = static_cast<WORD>(8 + pathBytes);
    const WORD reserved = 0;
    const WORD substOffset = 0;
    const WORD substLen = static_cast<WORD>(substBytes);
    const WORD printOffset = static_cast<WORD>(substBytes + sizeof(wchar_t));
    const WORD printLen = static_cast<WORD>(printBytes);
    std::memcpy(buf.data() + 0, &tag, 4);
    std::memcpy(buf.data() + 4, &dataLen, 2);
    std::memcpy(buf.data() + 6, &reserved, 2);
    std::memcpy(buf.data() + 8, &substOffset, 2);
    std::memcpy(buf.data() + 10, &substLen, 2);
    std::memcpy(buf.data() + 12, &printOffset, 2);
    std::memcpy(buf.data() + 14, &printLen, 2);
    std::memcpy(buf.data() + 16, substName.data(), substBytes);
    std::memcpy(buf.data() + 16 + printOffset, printName.data(), printBytes);

    DWORD returned = 0;
    const BOOL ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buf.data(), static_cast<DWORD>(buf.size()), nullptr, 0, &returned, nullptr);
    CloseHandle(h);
    return ok != 0;
}

struct TempRoot {
    fs::path dir;
    explicit TempRoot(const wchar_t* tag) {
        dir = fs::temp_directory_path() / (L"prestoide-cleanup-" + std::wstring(tag) + L"-" + std::to_wstring(GetCurrentProcessId()));
        project::CleanupResult ignored;
        project::removePathTree(dir, ignored);
        fs::create_directories(dir);
    }
    ~TempRoot() {
        project::CleanupResult ignored;
        project::removePathTree(dir, ignored);
    }
};

}  // namespace

TEST_CASE("removableBuildDir: 断る場合と許す場合") {
    TempRoot tmp(L"removable");
    const fs::path root = tmp.dir / L"proj";
    const fs::path sibling = tmp.dir / L"proj2";  // 文字列の前方一致が似る別フォルダ
    const fs::path other = tmp.dir / L"other";
    fs::create_directories(root / L".git");
    fs::create_directories(sibling);
    fs::create_directories(other);

    // 許す: 自動ビルド先 (CMakeCache.txt なし)
    const fs::path autoEmpty = root / L"cmake-build-presto-debug";
    fs::create_directories(autoEmpty);
    CHECK(project::removableBuildDir(root, root, autoEmpty));

    // 許す: 自動ビルド先 (CMakeCache.txt が source を指す)
    const fs::path autoValid = root / L"cmake-build-presto-release";
    fs::create_directories(autoValid);
    writeCache(autoValid, root);
    CHECK(project::removableBuildDir(root, root, autoValid));

    // 許す: プリセットのビルド先 (CMakeCache.txt があり source を指す)
    const fs::path presetValid = root / L"out" / L"dev";
    fs::create_directories(presetValid);
    writeCache(presetValid, root);
    CHECK(project::removableBuildDir(root, root, presetValid));

    // 断る: root 自身、親、外、名前が似ているだけの隣、.. で外へ出るパス
    CHECK_FALSE(project::removableBuildDir(root, root, root));
    CHECK_FALSE(project::removableBuildDir(root, root, tmp.dir));
    CHECK_FALSE(project::removableBuildDir(root, root, other));
    writeCache(sibling, root);
    CHECK_FALSE(project::removableBuildDir(root, root, sibling));
    CHECK_FALSE(project::removableBuildDir(root, root, root / L".." / L"proj2"));
    CHECK_FALSE(project::removableBuildDir(root, root, root / L"cmake-build-presto-debug" / L".."));

    // 断る: .git や source を含むフォルダ
    writeCache(root / L".git", root);
    CHECK_FALSE(project::removableBuildDir(root, root, root / L".git"));
    const fs::path subSource = root / L"sub" / L"src";
    fs::create_directories(subSource);
    writeCache(root / L"sub", subSource);
    CHECK_FALSE(project::removableBuildDir(root, subSource, root / L"sub"));

    // 断る: 名前が似ているだけ (cmake-build-presto でハイフン無し) で CMakeCache.txt なし
    const fs::path similarName = root / L"cmake-build-presto";
    fs::create_directories(similarName);
    CHECK_FALSE(project::removableBuildDir(root, root, similarName));

    // 断る: CMakeCache.txt のないプリセットのフォルダ
    const fs::path presetNoCache = root / L"out" / L"nocache";
    fs::create_directories(presetNoCache);
    CHECK_FALSE(project::removableBuildDir(root, root, presetNoCache));

    // 断る: 別プロジェクトを指す CMakeCache.txt (自動・プリセット両方)
    const fs::path autoWrong = root / L"cmake-build-presto-wrong";
    fs::create_directories(autoWrong);
    writeCache(autoWrong, other);
    CHECK_FALSE(project::removableBuildDir(root, root, autoWrong));

    const fs::path presetWrong = root / L"out" / L"wrong";
    fs::create_directories(presetWrong);
    writeCache(presetWrong, other);
    CHECK_FALSE(project::removableBuildDir(root, root, presetWrong));

    // 断る: 途中または末尾がジャンクション
    const fs::path jTarget = tmp.dir / L"jtarget";
    fs::create_directories(jTarget / L"build");
    writeCache(jTarget / L"build", root);
    const fs::path jMid = root / L"jmid";
    if (createJunction(jMid, jTarget)) {
        CHECK_FALSE(project::removableBuildDir(root, root, jMid / L"build"));
    }
    const fs::path jLeaf = root / L"cmake-build-presto-link";
    if (createJunction(jLeaf, jTarget)) {
        CHECK_FALSE(project::removableBuildDir(root, root, jLeaf));
    }
}

TEST_CASE("removePathTree と measurePathBytes: ジャンクション先保護、読み取り専用、使用中、長いパス") {
    TempRoot tmp(L"remove");

    // 1. ジャンクションの先を数えず、消さないこと
    const fs::path victimDir = tmp.dir / L"victim";
    writeBytes(victimDir / L"keep.txt", "0123456789");
    const fs::path box = tmp.dir / L"box";
    writeBytes(box / L"own.txt", "abcde");
    const fs::path link = box / L"link";
    REQUIRE(createJunction(link, victimDir));

    CHECK(project::measurePathBytes(box) == 5);  // victim の 10 バイトは数えない
    project::CleanupResult r1;
    project::removePathTree(box, r1);
    CHECK(r1.failures.empty());
    CHECK(r1.freedBytes == 5);
    CHECK_FALSE(fs::exists(box));
    CHECK(fs::exists(victimDir / L"keep.txt"));  // ジャンクションの先は無傷

    // 2. 読み取り専用ファイルを消すこと
    const fs::path roDir = tmp.dir / L"ro";
    const fs::path roFile = roDir / L"readonly.txt";
    writeBytes(roFile, "readonly!");
    REQUIRE(SetFileAttributesW(roFile.c_str(), FILE_ATTRIBUTE_READONLY) != 0);
    project::CleanupResult r2;
    project::removePathTree(roDir, r2);
    CHECK(r2.failures.empty());
    CHECK(r2.freedBytes == 9);
    CHECK_FALSE(fs::exists(roDir));

    // 3. 使用中のファイルは失敗として返し、ほかのファイルは続けて消すこと
    const fs::path busyDir = tmp.dir / L"busy";
    const fs::path lockedFile = busyDir / L"locked.bin";
    const fs::path freeFile = busyDir / L"free.bin";
    writeBytes(lockedFile, "1234");
    writeBytes(freeFile, "567890");
    HANDLE lock = CreateFileW(lockedFile.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(lock != INVALID_HANDLE_VALUE);
    project::CleanupResult r3;
    project::removePathTree(busyDir, r3);
    CloseHandle(lock);
    CHECK_FALSE(fs::exists(freeFile));
    CHECK(fs::exists(lockedFile));
    CHECK(r3.freedBytes == 6);
    REQUIRE(r3.failures.size() == 1);
    CHECK(core::samePath(r3.failures[0].path, lockedFile));
    CHECK_FALSE(r3.failures[0].reason.empty());

    // 4. 260 文字超の長いパスでも計測・削除できること
    fs::path deep = tmp.dir / L"long";
    for (int i = 0; i < 8; ++i) deep /= L"abcdefghij0123456789abcdefghij0123456789";
    REQUIRE(deep.wstring().size() > 270);
    const std::wstring deepExt = L"\\\\?\\" + deep.wstring();
    // 親を順に作成
    fs::path cur = tmp.dir / L"long";
    fs::create_directories(cur);
    for (int i = 0; i < 8; ++i) {
        cur /= L"abcdefghij0123456789abcdefghij0123456789";
        CreateDirectoryW((L"\\\\?\\" + cur.wstring()).c_str(), nullptr);
    }
    HANDLE fh = CreateFileW((deepExt + L"\\deep.txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(fh != INVALID_HANDLE_VALUE);
    DWORD written = 0;
    const char payload[] = "longpath";
    WriteFile(fh, payload, 8, &written, nullptr);
    CloseHandle(fh);
    CHECK(project::measurePathBytes(tmp.dir / L"long") == 8);
    project::CleanupResult r4;
    project::removePathTree(tmp.dir / L"long", r4);
    CHECK(r4.failures.empty());
    CHECK(r4.freedBytes == 8);
    CHECK_FALSE(fs::exists(tmp.dir / L"long"));
}

TEST_CASE("dataDir の掃除: 消えるものと残るもの (CPP_EDITOR_DATA を一時フォルダに固定)") {
    TempRoot tmp(L"appdata");
    const fs::path data = tmp.dir / L"data";
    SetEnvironmentVariableW(L"CPP_EDITOR_DATA", data.c_str());
    REQUIRE(core::samePath(core::dataDir(), data));

    // 消えるもの
    writeBytes(data / L"builds" / L"a.obj", "12345");
    writeBytes(data / L"single" / L"s-12345678" / L"CMakeLists.txt", "cmake");
    writeBytes(data / L"asm" / L"99999999-1" / L"out.asm", "nop");
    writeBytes(data / L"toolchain-msvc.json", "{}");
    writeBytes(data / L"state" / L"configure-11111111.json", "{}");
    writeBytes(data / L"state" / L"diagnostics-11111111.json", "{}");

    // 自分の PID の asm で使用中のものは飛ばす
    const fs::path selfAsmDir = data / L"asm" / (std::to_wstring(GetCurrentProcessId()) + L"-1");
    const fs::path selfAsmFile = selfAsmDir / L"out.asm";
    writeBytes(selfAsmFile, "mov");
    HANDLE asmLock = CreateFileW(selfAsmFile.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(asmLock != INVALID_HANDLE_VALUE);

    // 残すもの
    writeBytes(data / L"state.json", "{\"keep\":true}");
    writeBytes(data / L"sessions" / L"proj-0000.json", "{\"tabs\":[]}");
    writeBytes(data / L"state" / L"project-11111111.json", "{\"config\":\"debug\"}");

    const project::CleanupPlan plan = project::planAppCacheCleanup(data);
    CHECK(plan.bytes >= 5 + 5 + 3 + 2 + 2 + 2);
    CHECK_FALSE(plan.targets.empty());

    const project::CleanupResult res = project::cleanAppCache(data);
    CloseHandle(asmLock);
    CHECK(res.failures.empty());  // 自分の使用中 asm は失敗扱いにせず飛ばす
    CHECK(res.freedBytes >= 5 + 5 + 3 + 2 + 2 + 2);

    // 消えたことの確認
    CHECK_FALSE(fs::exists(data / L"builds"));
    CHECK_FALSE(fs::exists(data / L"single"));
    CHECK_FALSE(fs::exists(data / L"asm" / L"99999999-1"));
    CHECK_FALSE(fs::exists(data / L"toolchain-msvc.json"));
    CHECK_FALSE(fs::exists(data / L"state" / L"configure-11111111.json"));
    CHECK_FALSE(fs::exists(data / L"state" / L"diagnostics-11111111.json"));

    // 残ったことの確認
    CHECK(fs::exists(selfAsmFile));
    CHECK(fs::exists(data / L"state.json"));
    CHECK(fs::exists(data / L"sessions" / L"proj-0000.json"));
    CHECK(fs::exists(data / L"state" / L"project-11111111.json"));
}
