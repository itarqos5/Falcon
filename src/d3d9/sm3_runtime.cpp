// Shader pack translation for the Direct3D 9 renderer (falcon/gfx/shader_translation.hpp): the programs
// of a pack are translated on worker threads with the in-process translator (sm3_translate.cpp), and
// complete programs are written to the cache (%LOCALAPPDATA%\Falcon\game\26.4\shaders_cache\d3d9) where
// the pipeline finds them by the hash of their GLSL pair when it loads the pack.

#include "falcon/gfx/shader_translation.hpp"

#include "falcon/d3d9/sm3_translate.hpp"
#include "falcon/util/log.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace falcon {
namespace {

namespace fs = std::filesystem;

constexpr int kCompileTimeoutSeconds = 120;
constexpr int kMaxWorkers = 4;

struct Job {
    struct Item {
        std::string name;
        std::string hash;
        std::string vertex;
        std::string fragment;
    };

    std::string packName;
    std::string cacheDir;
    std::vector<Item> items;  // programs still to translate
    int total = 0;            // every program of the pack (one per GLSL pair)
    int baseDone = 0;         // programs already in the cache, or that failed earlier
    int baseFailed = 0;       // those that failed earlier
    std::atomic<int> next{0};
    std::atomic<int> doneWork{0};
    std::atomic<int> failedWork{0};
    std::atomic<bool> cancelled{false};
};

struct Manager {
    std::mutex mutex;
    std::shared_ptr<Job> current;
    ShaderTranslationStatus last;
    std::set<std::string> failedHashes;  // programs this run could not translate (until Clear cache)
};

// (Never destroyed: worker threads detached from a cancelled job may still finish after main() returns.)
Manager& manager() {
    static Manager* instance = new Manager();
    return *instance;
}

bool cachedProgramExists(const fs::path& dir, const std::string& hash) {
    if (dir.empty()) return false;
    std::error_code ec;
    const fs::path vert = dir / (hash + ".vert.hlsl");
    const fs::path frag = dir / (hash + ".frag.hlsl");
    return fs::is_regular_file(vert, ec) && fs::is_regular_file(frag, ec) && fs::file_size(vert, ec) > 0 && fs::file_size(frag, ec) > 0;
}

// Writes through a temporary file in the same folder so a cache entry is either absent or complete.
bool writeCacheFile(const fs::path& path, const std::string& data) {
    const fs::path temp = path.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!out) {
            out.close();
            std::error_code ignored;
            fs::remove(temp, ignored);
            return false;
        }
    }
    std::error_code ec;
    fs::rename(temp, path, ec);
    if (ec) {  // (a leftover file from an interrupted run: replace it)
        std::error_code ignored;
        fs::remove(path, ignored);
        ec.clear();
        fs::rename(temp, path, ec);
    }
    if (ec) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        return false;
    }
    return true;
}

std::string shortDetail(std::string text) {
    for (char& ch : text) {
        if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
    }
    if (text.size() > 160) text.resize(160);
    return text;
}

void logFailure(const std::string& packName, const std::string& program, const sm3::ProgramTranslation& tr) {
    const auto describe = [](const std::string& kind, const std::string& detail) {
        if (detail.empty()) return kind;
        return kind + " (" + shortDetail(detail) + ")";
    };
    std::string why;
    if (tr.vertexKind != "OK") why += "vertex: " + describe(tr.vertexKind, tr.vertexDetail);
    if (tr.fragmentKind != "OK") why += std::string(why.empty() ? "" : "; ") + "fragment: " + describe(tr.fragmentKind, tr.fragmentDetail);
    if (why.empty()) why = "unknown error";
    log::warn("shaders", "'%s': program %s could not be translated, it is left out: %s", packName.c_str(), program.c_str(), why.c_str());
}

void runWorker(std::shared_ptr<Job> job) {
    const fs::path cacheDir(job->cacheDir);
    while (!job->cancelled.load()) {
        const int index = job->next.fetch_add(1);
        if (index >= static_cast<int>(job->items.size())) break;
        const Job::Item item = job->items[static_cast<std::size_t>(index)];

        // A cancelled job does not start new compiler helpers; the check in progress returns at once.
        sm3::Checker checker = [&job](const std::string& stage, const std::string& hlsl, int flags, int timeoutSeconds) {
            if (job->cancelled.load()) return sm3::CompileAnswer{false, true, flags, "cancelled"};
            return sm3::compileCheck(stage, hlsl, flags, timeoutSeconds);
        };

        bool ok = false;
        bool failed = false;
        bool wroteFailed = false;
        sm3::ProgramTranslation translation;
        try {
            translation = sm3::translateProgram(item.name, item.vertex, item.fragment, checker, kCompileTimeoutSeconds);
            ok = translation.ok;
        } catch (const std::exception& e) {
            log::warn("shaders", "'%s': program %s threw while translating: %s", job->packName.c_str(), item.name.c_str(), e.what());
            failed = true;
        } catch (...) {
            log::warn("shaders", "'%s': program %s threw while translating", job->packName.c_str(), item.name.c_str());
            failed = true;
        }

        // The cache write happens under the manager lock, with the job checked first: Clear cache can
        // run at any time, and a worker that was in flight must not put files back after it cleared.
        bool finished = false;
        ShaderTranslationStatus finalStatus;
        {
            Manager& m = manager();
            std::lock_guard<std::mutex> lock(m.mutex);
            if (job->cancelled.load() || m.current != job) break;  // (cancelled, replaced or cleared while translating)
            if (ok) {
                ok = writeCacheFile(cacheDir / (item.hash + ".vert.hlsl"), translation.vertexHlsl) &&
                     writeCacheFile(cacheDir / (item.hash + ".frag.hlsl"), translation.fragmentHlsl);
                wroteFailed = !ok;
                failed = !ok;
            } else {
                failed = true;
            }
            job->doneWork.fetch_add(1);
            if (failed) {
                job->failedWork.fetch_add(1);
                m.failedHashes.insert(item.hash);
            }
            const int done = job->baseDone + job->doneWork.load();
            if (done >= job->total) {
                finalStatus = {false, job->packName, job->total, done, job->baseFailed + job->failedWork.load()};
                m.last = finalStatus;
                m.current.reset();
                finished = true;
            }
        }
        if (wroteFailed) {
            log::warn("shaders", "'%s': program %s could not be written to the shader cache (%s)", job->packName.c_str(), item.name.c_str(),
                      job->cacheDir.c_str());
        } else if (failed) {
            logFailure(job->packName, item.name, translation);
        } else {
            log::line("shaders: translated %s (%s)\n", item.name.c_str(), job->packName.c_str());
        }
        if (finished) {
            if (finalStatus.failed > 0) {
                log::line("shaders: '%s' translated (%d / %d programs, %d failed)\n", job->packName.c_str(), finalStatus.done, finalStatus.total,
                          finalStatus.failed);
            } else {
                log::line("shaders: '%s' translated (%d / %d programs)\n", job->packName.c_str(), finalStatus.done, finalStatus.total);
            }
            break;
        }
    }
}

}  // namespace

void shaderTranslationBegin(const std::string& packName, const std::vector<ShaderTranslationProgram>& programs) {
    Manager& m = manager();
    const std::string cacheDir = sm3::shaderCacheDir();
    auto job = std::make_shared<Job>();
    job->packName = packName;
    job->cacheDir = cacheDir;

    // Which programs are already complete on disk (no lock needed), and which remain before asking
    // what failed earlier in this run.
    struct Pending {
        Job::Item item;
    };
    std::vector<Pending> unresolved;
    std::set<std::string> seen;
    int total = 0;
    int cached = 0;
    const fs::path cachePath(cacheDir);
    for (const ShaderTranslationProgram& program : programs) {
        const std::string hash = sm3::cacheName(program.vertex, program.fragment);
        if (!seen.insert(hash).second) continue;  // (two program names with the same pair: one cache entry)
        ++total;
        if (cachedProgramExists(cachePath, hash)) {
            ++cached;
            continue;
        }
        unresolved.push_back(Pending{Job::Item{program.name, hash, program.vertex, program.fragment}});
    }

    int workers = 0;
    {
        std::lock_guard<std::mutex> lock(m.mutex);
        if (m.current) {
            m.current->cancelled.store(true);
            m.current.reset();
        }
        job->total = total;
        job->baseDone = cached;
        for (Pending& entry : unresolved) {
            if (m.failedHashes.count(entry.item.hash) != 0) {
                ++job->baseDone;
                ++job->baseFailed;
            } else {
                job->items.push_back(std::move(entry.item));
            }
        }
        if (job->items.empty() || cacheDir.empty()) {
            const int failed = cacheDir.empty() ? total : job->baseFailed;
            m.last = {false, packName, total, total, failed};
            if (cacheDir.empty() && total > 0) {
                log::warn("shaders", "'%s': no shader cache folder is available, the pack cannot be translated", packName.c_str());
            }
            return;
        }
        m.current = job;
        m.last = {true, packName, total, job->baseDone, job->baseFailed};
        unsigned hardware = std::thread::hardware_concurrency();
        if (hardware == 0) hardware = 2;
        workers = std::min<int>({kMaxWorkers, static_cast<int>(job->items.size()), std::max(1, static_cast<int>(hardware))});
        log::line("shaders: translating '%s' (%zu of %d programs need it, %d already cached)\n", packName.c_str(), job->items.size(), total,
                  cached);
    }
    for (int i = 0; i < workers; ++i) {
        try {
            std::thread(runWorker, job).detach();
        } catch (const std::exception& e) {
            log::warn("shaders", "could not start a translation worker for '%s': %s", packName.c_str(), e.what());
        }
    }
}

void shaderTranslationCancel() {
    Manager& m = manager();
    std::lock_guard<std::mutex> lock(m.mutex);
    if (m.current) {
        m.current->cancelled.store(true);
        m.current.reset();
    }
    m.last = {};
}

ShaderTranslationStatus shaderTranslationStatus() {
    Manager& m = manager();
    std::lock_guard<std::mutex> lock(m.mutex);
    if (m.current) {
        const Job& job = *m.current;
        return ShaderTranslationStatus{true, job.packName, job.total, job.baseDone + job.doneWork.load(), job.baseFailed + job.failedWork.load()};
    }
    return m.last;
}

bool shaderTranslationSupported() { return true; }

void shaderTranslationClearCache() {
    Manager& m = manager();
    const std::string dir = sm3::shaderCacheDir();
    if (dir.empty()) return;
    int removed = 0;
    {
        std::lock_guard<std::mutex> lock(m.mutex);
        if (m.current) {
            m.current->cancelled.store(true);
            m.current.reset();
        }
        m.last = {};
        m.failedHashes.clear();
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec)) continue;
            fs::remove(entry.path(), ec);
            if (!ec) ++removed;
        }
    }
    log::line("shaders: cache cleared (%d files removed from %s)\n", removed, dir.c_str());
}

}  // namespace falcon
