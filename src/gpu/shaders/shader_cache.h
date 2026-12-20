// SPDX-License-Identifier: GPL-2.0-or-later
// Persistence of what the JIT translates: `jit-hash2-*.cache` holds its shaders (SPIR-V) and driver binaries (VK_EXT_shader_object).
// Records are zstd frames; once enough have been seen, a dictionary trained on them is stored in the file and used by the records
// that follow. A translation key points to a content record (index records), so variants with the same SPIR-V are stored, and
// compiled by the driver, once. The file is mapped and indexed when it is configured; a record is decompressed when it is asked for.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Gpu {
// Content version of the cache file: bump it when a change makes the SPIR-V (or driver binary) stored for a key stale - the
// translator's output, the shader layouts, the key. A file of another version is discarded (and rewritten) when the game starts.
// 1: the first public release. 2: the pipeline paths' release with SGPR spills kept per invocation. 3: 128-byte push constants,
// the mirror's address in set 1 (AMD's limit). 4: specular anti-aliasing. 5: its NaN-safe lobe. 6: structured loop dead-tail skip,
// 32-bit mask ops, CFG dead-ballot elimination, single-mip explicit LOD 0, and wave32. 7: explicit LOD 0 on single-mip samples whose
// sampler provably makes it identical to implicit (equal mag/min filters, no anisotropy). 8: independent ray termination in Dead
// Nation's screen-space reflections. 9: compensate projection jitter in Dead Nation's screen-space reflections. 10: compensate it in
// Dead Nation's wet surfaces too. 12: average their reflection over fixed directions instead of following the animated noise.
// 13: smooth the steps of the 8-bit normal they read.
inline constexpr std::uint32_t kJitCacheVersion = 13;

struct CachedShader {
    std::uint32_t stage = 0;
    std::uint64_t out_mask = 0;  // VS: exported parameters
    std::vector<std::uint32_t> spirv;
};

struct CachedBinary {
    std::uint64_t out_mask = 0;  // VS: exported parameters
    std::vector<std::uint8_t> data;
};

// Upper-case name of a WAD from a game path ("/app0/EXEC/WAD/PS4_LE/R_FX.WAD" -> "R_FX"); empty for other files.
std::string WadName(const char* path);

class ShaderCache {
public:
    struct Progress {
        std::uint32_t done, total, pipelines_done, pipelines_total;
        std::uint64_t done_weight, total_weight;  // the same jobs weighed by their expected cost (the remaining-time estimate)
    };

    static ShaderCache& Instance();
    // Loads the cache from `dir` (created if missing). Without it the cache stays disabled.
    void Configure(const std::filesystem::path& dir);
    bool Enabled() const { return enabled; }
    const std::filesystem::path& Directory() const { return dir; }
    // A shader is a translation key -> content (the SPIR-V and its exports, identified by ContentHash) -> record. Variants
    // whose SPIR-V is the same share one record, and one driver binary (a binary depends only on the SPIR-V and its stage).
    static std::uint64_t ContentHash(std::span<const std::uint32_t> spirv, std::uint64_t out_mask);
    bool Contains(std::uint64_t key) const;
    std::uint64_t ContentOf(std::uint64_t key) const;  // 0: the key has no shader
    std::shared_ptr<const CachedShader> Find(std::uint64_t key);
    // A shader the JIT translated for a draw. It waits in memory (the run keeps using it) and is hashed, compressed and written by
    // Flush: the draw path and the compile threads do no I/O and no hashing.
    void Record(std::uint64_t key, std::uint32_t stage, std::uint64_t out_mask, std::span<const std::uint32_t> spirv);
    // Deferred writes (shaders recorded by the JIT): something is waiting; wakes the flush thread.
    void Dirty();
    // Bytes the game streamed into guest memory (file reads, mappings): a lot of them within a moment is a loading screen.
    void Streamed(std::uint64_t bytes) { streamed.fetch_add(bytes, std::memory_order_relaxed); }
    // Writes everything waiting now (`all_threads`: at exit, nothing else is running).
    void Flush(const char* why, bool all_threads);
    // Driver binaries (VK_EXT_shader_object): opaque data of one content for the GPU and driver, under a key the caller derives
    // from the content and the GPU/driver.
    bool ContainsBinary(std::uint64_t key) const;
    std::shared_ptr<const CachedBinary> FindBinary(std::uint64_t key);
    bool StoreBinary(std::uint64_t key, std::uint64_t out_mask, std::span<const std::uint8_t> data);
    void SetPipelineCacheFlusher(std::function<void(bool exit)> fn);  // called by every flush; `exit`: the last one
    void WadOpened(const char* path);
    // End of the run: trains the dictionaries and flushes.
    void Finish();
    // Compilations queued and finished, for the loading screen.
    void Queued(std::uint32_t weight = 1) { total.fetch_add(1, std::memory_order_relaxed), total_weight.fetch_add(weight, std::memory_order_relaxed); }
    void Completed(std::uint32_t weight = 1) { done.fetch_add(1, std::memory_order_relaxed), done_weight.fetch_add(weight, std::memory_order_relaxed); }
    void PipelineQueued() { pipeline_total.fetch_add(1, std::memory_order_relaxed); }
    void PipelineCompleted() { pipeline_done.fetch_add(1, std::memory_order_relaxed); }
    Progress Snapshot() const {
        return {done.load(std::memory_order_relaxed), total.load(std::memory_order_relaxed), pipeline_done.load(std::memory_order_relaxed),
                pipeline_total.load(std::memory_order_relaxed), done_weight.load(std::memory_order_relaxed), total_weight.load(std::memory_order_relaxed)};
    }
    ~ShaderCache();

private:
    struct Loc {
        std::uint64_t offset, out_mask;  // offset of the packed data in the mapped file
        std::uint32_t packed, raw, stage;
    };
    struct View;
    struct Dict;  // zstd dictionary trained on the records of one type (shaders, binaries)
    bool Append(std::uint32_t type, std::uint32_t stage, std::uint64_t key, std::uint64_t out_mask, const void* data, std::size_t bytes);
    std::vector<std::uint8_t> Decode(std::uint32_t type, const Loc& loc);
    std::shared_ptr<View> Mapped(std::uint64_t end);  // the file mapped up to at least `end` (null: it is shorter)
    void Train(std::uint32_t type);
    std::shared_ptr<const CachedShader> FindContent(std::uint64_t content);
    // Hashes and writes a shader (once per content) and links the key to it; `keep` is the decoded shader to hold for the run.
    std::uint64_t Commit(std::uint64_t key, std::uint32_t stage, std::uint64_t out_mask, std::span<const std::uint32_t> spirv, const std::shared_ptr<const CachedShader>& keep);
    void Link(std::uint64_t key, std::uint64_t content);
    struct Pair {
        std::uint64_t a, b;
    };
    void PutPairs(std::uint32_t type, std::vector<Pair>& items);  // the lock is held
    bool enabled = false;
    std::filesystem::path dir;
    mutable std::shared_mutex lock;
    std::unordered_map<std::uint64_t, std::shared_ptr<const CachedShader>> shaders;  // decoded, by content
    std::unordered_map<std::uint64_t, Loc> locs[2];  // records of the file (shaders by content, binaries)
    std::unordered_set<std::uint64_t> writing[2];    // keys currently being compressed/appended (under lock)
    std::unordered_map<std::uint64_t, std::uint64_t> index;  // key -> content
    std::vector<Pair> index_new;                             // links not written yet (written in batches)
    std::unordered_map<std::uint64_t, std::shared_ptr<const CachedShader>> recent;  // recorded by the JIT, not written yet, by key
    std::shared_ptr<View> view;  // the file as mapped when last needed; a snapshot stays valid for a decode in progress
    std::uint64_t file_end = 0;
    std::ofstream out;
    std::unique_ptr<Dict> dicts[2];
    void Put(std::uint32_t type, std::uint32_t stage, std::uint64_t key, std::uint64_t out_mask, std::uint32_t raw, const void* packed, std::uint32_t n);
    // Deferred writes. The flush thread (low priority, started by the first Dirty) sleeps until something waits, then looks every
    // tick at what the game streamed and which WADs it opened: a loading screen (many WADs, or a lot of data read) is where
    // the writes go, as is a burst of compilations that has just finished with enough shaders waiting.
    struct Pending {
        std::uint64_t key, out_mask;
        std::uint32_t stage;
        std::shared_ptr<const CachedShader> shader;
    };
    void FlushLoop(const std::stop_token& stop);
    std::mutex pending_lock;
    std::vector<Pending> pending;
    std::atomic<std::uint64_t> streamed{0};
    std::atomic<std::uint32_t> wad_opens{0};
    std::atomic<bool> dirty{false};
    std::mutex flush_lock;
    std::condition_variable_any flush_cv;
    std::jthread flusher;
    std::mutex flush_cb_lock;
    std::function<void(bool exit)> flush_pipeline_cache_cb;
    std::atomic<std::uint32_t> done{0}, total{0}, pipeline_done{0}, pipeline_total{0};
    std::atomic<std::uint64_t> done_weight{0}, total_weight{0};
};
} // namespace Gpu
