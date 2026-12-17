// 裏スレッドの測定ワーカー。UI スレッドでは測らず、結果を PostMessage で知らせる
#pragma once

#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <thread>

#include "app_state.h"
#include "vst3_processor.h"

namespace scope {

inline std::string wideToUtf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}

inline std::wstring utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

inline std::string nowTimeText() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &t);
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
    return std::string(buf);
}

inline uint64_t getFileWriteTime64(const fs::path& p) {
    if (p.empty()) return 0;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &data)) return 0;
    return (static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
           static_cast<uint64_t>(data.ftLastWriteTime.dwLowDateTime);
}

// .vst3 か (ファイル、またはバンドルの中の DLL)
inline bool isVst3Path(const fs::path& p) { return !dsp_scope::vst3::bundleRootOf(p).empty() || dsp_scope::vst3::hasVst3Ext(p); }

// 標準のフォルダー %CommonProgramFiles%\VST3 にあるもの。ファイル名だけで並べる (ここではプラグインを読まない)
inline std::vector<fs::path> installedVst3() {
    std::vector<fs::path> out;
    wchar_t buf[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"CommonProgramFiles", buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return out;
    const fs::path root = fs::path(buf) / L"VST3";
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return out;
    // ベンダーのフォルダーに入っているものもあるので、2 階層まで見る。バンドルの中には入らない
    std::vector<std::pair<fs::path, int>> stack{{root, 0}};
    while (!stack.empty()) {
        auto [dir, depth] = stack.back();
        stack.pop_back();
        for (const auto& e : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
            std::error_code ec2;
            const fs::path p = e.path();
            if (dsp_scope::vst3::hasVst3Ext(p)) out.push_back(p);
            else if (e.is_directory(ec2) && depth < 1) stack.push_back({p, depth + 1});
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// DLL と VST3 を同じように扱うための入れ物。測るときは cur を使う
struct Backend {
    dsp_scope::DllProcessor dll;
    dsp_scope::vst3::Vst3Processor vst;
    dsp_scope::Processor* cur = nullptr;

    bool load(const fs::path& path, int classIndex, std::string& err) {
        unload();
        if (isVst3Path(path)) {
            if (!vst.load(path, err)) return false;
            if (!vst.instantiate(classIndex, err)) {
                vst.unload();
                return false;
            }
            cur = &vst;
            return true;
        }
        if (!dll.load(path, err)) return false;
        cur = &dll;
        return true;
    }
    void unload() {
        dll.unload();
        vst.unload();
        cur = nullptr;
    }
};

constexpr int kFftSize = 32768;
constexpr int kBlockSize = 512;

class MeasureWorker {
public:
    MeasureWorker() = default;
    ~MeasureWorker() { stop(); }

    MeasureWorker(const MeasureWorker&) = delete;
    MeasureWorker& operator=(const MeasureWorker&) = delete;

    void start(HWND notifyHwnd, UINT notifyMsg) {
        if (running_) return;
        notifyHwnd_ = notifyHwnd;
        notifyMsg_ = notifyMsg;
        stopRequested_ = false;
        running_ = true;
        thread_ = std::thread([this] { run(); });
    }

    void stop() {
        if (!running_) return;
        {
            std::lock_guard lk(mu_);
            stopRequested_ = true;
            hasPending_ = false;
        }
        cv_.notify_all();
        if (thread_.joinable()) thread_.join();
        running_ = false;
    }

    // 最新のジョブだけを保持し、古い未実行ジョブは上書きする (スライダーを速く動かしても溜まらない)
    void submit(WorkerJob job) {
        {
            std::lock_guard lk(mu_);
            pendingJob_ = std::move(job);
            hasPending_ = true;
        }
        cv_.notify_one();
    }

    std::deque<WorkerResult> takeResults() {
        std::deque<WorkerResult> out;
        std::lock_guard lk(resMu_);
        out.swap(results_);
        return out;
    }

private:
    void run() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);  // プラグインが COM を使うことがあるため
        Backend proc;
        for (;;) {
            WorkerJob job;
            {
                std::unique_lock lk(mu_);
                cv_.wait(lk, [this] { return stopRequested_ || hasPending_; });
                if (stopRequested_) break;
                job = std::move(pendingJob_);
                hasPending_ = false;
            }

            WorkerResult res = executeJob(proc, job);
            {
                std::lock_guard lk(resMu_);
                results_.push_back(std::move(res));
            }
            if (notifyHwnd_) PostMessageW(notifyHwnd_, notifyMsg_, 0, 0);
        }
        proc.unload();
        CoUninitialize();
    }

    WorkerResult executeJob(Backend& proc, const WorkerJob& job) {
        WorkerResult res;
        res.generation = job.generation;
        res.timestampText = nowTimeText();
        res.sampleRate = job.sampleRate;

        fs::path targetPath = job.preferredPath;
        int targetClass = job.preferredClass;

        if (job.kind == WorkerJob::Kind::HealthCheck) {
            if (targetPath.empty()) {
                res.error = "チェック対象が選ばれていません";
                return res;
            }
            res.measuredPath = targetPath;
            res.measuredClass = targetClass;
            res.measuredFileName = wideToUtf8(targetPath.filename().wstring());
            res.measuredMtime = getFileWriteTime64(targetPath);

            std::string loadErr;
            if (!proc.load(targetPath, targetClass, loadErr)) {
                auto hr = std::make_shared<dsp_scope::HealthResult>(dsp_scope::measureHealth(proc.dll, loadErr));
                res.health = std::move(hr);
                return res;
            }
            res.abi = proc.cur->abiVersion();
            res.inCh = proc.cur->inputChannels();
            res.outCh = proc.cur->outputChannels();

            auto hr = std::make_shared<dsp_scope::HealthResult>(
                dsp_scope::measureHealth(*proc.cur, std::string{}, [&](int done, int total, const std::string& title) {
                    WorkerResult prog;
                    prog.generation = job.generation;
                    prog.isHealthProgress = true;
                    prog.healthDone = done;
                    prog.healthTotal = total;
                    prog.healthCurrentTitle = title;
                    {
                        std::lock_guard lk(resMu_);
                        results_.push_back(std::move(prog));
                    }
                    if (notifyHwnd_) PostMessageW(notifyHwnd_, notifyMsg_, 0, 0);
                }));
            res.health = std::move(hr);
            proc.unload();
            return res;
        }

        if (job.kind == WorkerJob::Kind::ScanAndMeasure) {
            res.updatedTargets = true;
            std::string probeErr;
            // ビルドしたもの (成果物がある DLL と VST3 のうち、読めるもの)
            for (const auto& cand : job.candidates) {
                std::error_code ec;
                if (cand.dllPath.empty() || !fs::exists(cand.dllPath, ec)) continue;
                const std::string fileName = wideToUtf8(cand.dllPath.filename().wstring());
                const std::string base = cand.targetName.empty() ? fileName : (cand.targetName + " (" + fileName + ")");
                if (isVst3Path(cand.dllPath)) {
                    // クラスの一覧だけ読む (インスタンスは作らない)
                    if (!proc.vst.load(cand.dllPath, probeErr)) continue;
                    const auto names = proc.vst.classNames();
                    for (size_t i = 0; i < names.size(); ++i) {
                        TargetEntry entry;
                        entry.dllPath = cand.dllPath;
                        entry.fileName = fileName;
                        entry.classIndex = static_cast<int>(i);
                        entry.label = names.size() == 1 ? base : (names[i] + " (" + (cand.targetName.empty() ? fileName : cand.targetName) + ")");
                        res.validTargets.push_back(std::move(entry));
                    }
                    proc.vst.unload();
                } else if (proc.dll.load(cand.dllPath, probeErr)) {
                    TargetEntry entry;
                    entry.dllPath = cand.dllPath;
                    entry.fileName = fileName;
                    entry.label = base;
                    res.validTargets.push_back(std::move(entry));
                    proc.dll.unload();
                }
            }
            // インストール済みの VST3 は、ファイル名だけで一覧の後ろに足す (選ばれるまで読み込まない)
            if (job.scanInstalled) {
                for (const auto& p : installedVst3()) {
                    TargetEntry entry;
                    entry.dllPath = p;
                    entry.fileName = wideToUtf8(p.filename().wstring());
                    entry.label = wideToUtf8(p.stem().wstring()) + " (インストール済み)";
                    entry.classIndex = 0;
                    entry.installed = true;
                    res.validTargets.push_back(std::move(entry));
                }
            }
            if (res.validTargets.empty()) return res;

            bool foundPreferred = false;
            if (!targetPath.empty()) {
                for (const auto& t : res.validTargets) {
                    if (t.dllPath == targetPath && t.classIndex == targetClass) {
                        foundPreferred = true;
                        break;
                    }
                }
            }
            if (!foundPreferred) {
                targetPath = res.validTargets.front().dllPath;
                targetClass = res.validTargets.front().classIndex;
            }
        }

        if (targetPath.empty()) {
            res.error = "測定対象が選ばれていません";
            return res;
        }

        res.measuredPath = targetPath;
        res.measuredClass = targetClass;
        res.measuredFileName = wideToUtf8(targetPath.filename().wstring());
        res.measuredMtime = getFileWriteTime64(targetPath);

        std::string err;
        if (!proc.load(targetPath, targetClass, err)) {
            res.error = err;
            return res;
        }
        res.abi = proc.cur->abiVersion();
        res.inCh = proc.cur->inputChannels();
        res.outCh = proc.cur->outputChannels();

        const int ch = std::max(res.inCh, res.outCh);
        if (!proc.cur->prepare(job.sampleRate, kBlockSize, ch, err)) {
            res.error = err;
            proc.unload();
            return res;
        }
        res.params = proc.cur->params();
        res.latency = proc.cur->latency();
        // 画面で選んだ値を入れる (無い id はプラグインの既定のまま)
        for (size_t i = 0; i < res.params.size(); ++i) {
            const auto it = job.params.find(res.params[i].id);
            if (it != job.params.end()) {
                std::string ignore;
                proc.cur->setParam(static_cast<int>(i), it->second, ignore);
            }
        }
        for (size_t i = 0; i < res.params.size(); ++i) {
            const double v = proc.cur->getParam(static_cast<int>(i));
            res.paramValues.push_back(v);
            res.paramDisplay.push_back(proc.cur->paramDisplay(static_cast<int>(i), v));
        }
        dsp_scope::Processor& procRef = *proc.cur;

        if (job.withLinear) {
            dsp_scope::MeasureOptions opt;
            opt.sampleRate = job.sampleRate;
            opt.fftSize = kFftSize;
            opt.block = kBlockSize;
            auto linear = std::make_shared<dsp_scope::LinearResult>(dsp_scope::measureLinear(procRef, opt));
            if (!linear->ok) res.error = linear->error;
            res.linear = std::move(linear);
        }
        res.hasMeasurement = true;

        // モードごとの測定 (開いているタブのものだけ)
        std::string modeErr;
        switch (job.mode) {
            case Mode::Harmonic: {
                dsp_scope::HarmonicOptions o;
                o.sampleRate = job.sampleRate;
                o.freqHz = job.stimFreq;
                o.levelDb = job.stimLevelDb;
                o.wiring = job.wiring;
                o.block = kBlockSize;
                auto r = std::make_shared<dsp_scope::HarmonicResult>(dsp_scope::measureHarmonic(procRef, o));
                if (!r->ok) modeErr = r->error;
                res.harmonic = std::move(r);
                break;
            }
            case Mode::Imd: {
                dsp_scope::ImdOptions o;
                o.kind = job.imdKind;
                o.sampleRate = job.sampleRate;
                o.levelDb = job.stimLevelDb;
                o.wiring = job.wiring;
                o.block = kBlockSize;
                auto r = std::make_shared<dsp_scope::ImdResult>(dsp_scope::measureImd(procRef, o));
                if (!r->ok) modeErr = r->error;
                res.imd = std::move(r);
                break;
            }
            case Mode::Hammerstein: {
                dsp_scope::HammersteinOptions o;
                o.sampleRate = job.sampleRate;
                o.levelDb = job.stimLevelDb;
                o.maxOrder = job.hammersteinOrder;
                o.wiring = job.wiring;
                o.block = kBlockSize;
                // 先に短いスイープ (48 kHz で約 2.7 秒ぶん、計算は 0.3 秒ほど) で測って出し、
                // ほかの仕事が来ていなければ、長いスイープで測り直して置き換える (プログレッシブ)
                auto r = std::make_shared<dsp_scope::HammersteinResult>(dsp_scope::measureHammerstein(procRef, o));
                if (!r->ok) {
                    modeErr = r->error;
                    res.hammerstein = std::move(r);
                    break;
                }
                {
                    WorkerResult preview;
                    preview.generation = job.generation;
                    preview.isHammersteinPreview = true;
                    preview.hammerstein = r;
                    {
                        std::lock_guard lk(resMu_);
                        results_.push_back(std::move(preview));
                    }
                    if (notifyHwnd_) PostMessageW(notifyHwnd_, notifyMsg_, 0, 0);
                }
                res.hammerstein = r;
                bool superseded = false;
                {
                    std::lock_guard lk(mu_);
                    superseded = hasPending_ || stopRequested_;
                }
                if (!superseded) {
                    o.sweepLen = dsp_scope::refinedHammersteinSweepLen(job.sampleRate);
                    o.cancelled = [this] {
                        std::lock_guard lk(mu_);
                        return hasPending_ || stopRequested_;
                    };
                    auto fine = std::make_shared<dsp_scope::HammersteinResult>(dsp_scope::measureHammerstein(procRef, o));
                    if (fine->ok) {
                        fine->refined = true;
                        res.hammerstein = std::move(fine);
                    }
                }
                break;
            }
            case Mode::Scope: {
                dsp_scope::ScopeOptions o;
                o.wave = job.waveform;
                o.sampleRate = job.sampleRate;
                o.freqHz = job.stimFreq;
                o.levelDb = job.stimLevelDb;
                o.cycles = job.cycles;
                o.wiring = job.wiring;
                o.block = kBlockSize;
                auto r = std::make_shared<dsp_scope::ScopeResult>(dsp_scope::measureScope(procRef, o));
                if (!r->ok) modeErr = r->error;
                res.scope = std::move(r);
                break;
            }
            case Mode::Dynamics: {
                dsp_scope::DynamicsOptions o;
                o.sampleRate = job.sampleRate;
                o.wiring = job.wiring;
                o.block = kBlockSize;
                auto r = std::make_shared<dsp_scope::DynamicsResult>(dsp_scope::measureDynamics(procRef, o));
                if (!r->ok) modeErr = r->error;
                res.dynamics = std::move(r);
                break;
            }
            default: break;
        }
        if (res.error.empty()) res.error = modeErr;
        // 元の DLL や一時コピーを握り続けないよう、測定後すぐ解放する
        proc.unload();
        return res;
    }

    HWND notifyHwnd_ = nullptr;
    UINT notifyMsg_ = 0;
    bool running_ = false;
    std::thread thread_;

    std::mutex mu_;
    std::condition_variable cv_;
    bool stopRequested_ = false;
    bool hasPending_ = false;
    WorkerJob pendingJob_;

    std::mutex resMu_;
    std::deque<WorkerResult> results_;
};

}  // namespace scope
