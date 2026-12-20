// SPDX-License-Identifier: GPL-2.0-or-later
#include "gpu/gpu_thread.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include "orbis/common/thread.h"
#include "orbis/common/util.h"
#include "main/config.h"
#include "main/cpu.h"
#include "orbis/core/linker.h"
#include "orbis/core/platform.h"
#include "present/presenter.h"
#include "gpu/buffers.h"
#include "gpu/dlaa_state.h"
#include "gpu/piece_hash.h"
#include "gpu/vk_gpu.h"
#include "main/host.h"
#include "orbis/common/futex.h"
#include "gpu/device.h"
#include "debug/cpu_probe.h"
#include "debug/frame_dump.h"
#include "debug/frame_recorder.h"
#include "debug/latency_probe.h"
#include "debug/live_boom.h"
#include "debug/live_frame.h"
#include "debug/render_probe.h"
#include "debug/s4_trace.h"
#include "debug/video_trace.h"

namespace Libraries::VideoOut {
extern std::atomic<u64> temp_vblank_loops, temp_vblank_flips;  // debug: read by the per-second line
}
namespace Fastnation::GuestMemory {
extern std::atomic<u64> temp_queries;  // debug
}

namespace Fastnation::GpuThread {
namespace {
u64 Clock() { return u64(std::chrono::steady_clock::now().time_since_epoch().count()); }

// GPU thread: command buffers run in submission order. The engine's flip buffer waits on a label the CPU writes after a
// flip (WAIT_REG_MEM); flips are queued by the guest threads themselves (VideoOut), so the wait never needs this thread.
std::mutex queue_mutex;
std::condition_variable_any queue_cv;
std::deque<std::function<void()>> submits;
std::jthread gpu_thread;
std::atomic<u64> submitted{0};
std::atomic<u64> copied{0};  // the last submit whose memory the renderer has staged (BeginFrame)
std::atomic<bool> gpu_stopped{false};
u64 processing = 0;              // the submit the GPU thread is on
std::atomic<u64> eop_submit{0};  // FlipSubmit
std::atomic<u64> eop_work{0};    // FlipWork
struct BegunFrame { u64 number, reflex; std::chrono::steady_clock::time_point start; };
thread_local BegunFrame begun{};             // BeginFrame, not submitted yet (the thread that begins a frame submits it)
u64 begun_frames = 0;                        // submitted ones (game main thread)
std::array<BegunFrame, 64> submitted_frames; // by submit; number 0: none began
std::atomic<u64> flipped{0};                 // the last frame whose flip took effect
std::atomic<u32> early_flips{0};             // one bit a flip: it had waited for its time
std::atomic<u32> queue_reserve{2};           // frames that may wait for their flips when another begins
std::atomic<bool> cinematic_active{false};
std::atomic<bool> retire_pending{false};
std::atomic<u64> wait_reg_mem_addr{0};

// The renderer, created on the GPU thread at the first submit after the window's device exists. FASTNATION_NULL_GPU=1 keeps
// the GPU null (fences only). Never destroyed: process exit tears the device down.
std::atomic<Gpu::Renderer*> live{nullptr};
Config graphics;
bool render_off = std::getenv("FASTNATION_NULL_GPU") != nullptr;
size_t notes_logged = 0;

// Debug: frame timing and counters logged once per second in debug builds.
std::atomic<u64> temp_late{0};                    // debug: frames copied after the next submit (the game already rewriting their arena)
std::atomic<u64> temp_held{0}, temp_held_us{0};   // debug: frame loop starts that waited for a copy (AwaitCopies)
double temp_render_ms[16]{};                      // debug: BeginFrame, chain, then the renderer's Stats::temp_ms (summed per second)
struct TempTimes {
    u64 frames = 0;
    double idle = 0, render = 0, record = 0, retire = 0, process = 0;
    std::chrono::steady_clock::time_point since = DiagNow();
} temp_t;

// ---- Video frame tracking ----
// The video frames the decoder produced, by guest address: each new frame gets a serial, so the texture and copy caches see a
// frame's content change even though its buffer address stays.
namespace VideoVersions {
struct Slot {
    std::atomic<u64> address{}, chroma{}, serial{};  // chroma: the NV12 UV plane's address
};
Slot slots[32];
std::atomic<u64> next_serial{};
u64 Serial(u64 address, bool* chroma = nullptr) {
    for (auto& slot : slots) {
        const u64 base = slot.address.load(std::memory_order_acquire);
        if (!base || (address != base && address != slot.chroma.load(std::memory_order_relaxed))) continue;
        if (chroma) *chroma = address != base;
        return slot.serial.load(std::memory_order_acquire);
    }
    return 0;
}
}  // namespace VideoVersions

// ---- PM4 command packet execution ----
enum Op : u32 {
    Nop = 0x10, WriteData = 0x37, MemSemaphore = 0x39, WaitRegMem = 0x3C, IndirectBuffer = 0x3F, EventWriteEop = 0x47,
    EventWriteEos = 0x48, ReleaseMem = 0x49, DmaData = 0x50,
};

template <class T> void Store(u64 address, T value) {
    std::atomic_ref(*reinterpret_cast<T*>(address)).store(value, std::memory_order_release);
}
u32 Load(u64 address) { return std::atomic_ref(*reinterpret_cast<u32*>(address)).load(std::memory_order_acquire); }

// Debug: WAIT_REG_MEM packets that had to wait, since the last per-second line.
struct {
    u64 n = 0, addr = 0;
    u32 ref = 0, fn = 0;
    double ms = 0;
} temp_waits;

// Before the flip interrupt: the frame is on the GPU, maybe not finished.
void NoteFlip() {
    if (const auto* p = Vulkan::Get().presentation) eop_work.store(p->values[0], std::memory_order_relaxed);  // this thread's submits
    eop_submit.store(processing, std::memory_order_release);
}

// EVENT_WRITE_EOP / RELEASE_MEM data_sel and int_sel.
void Fence(u64 address, u32 data_sel, u32 int_sel, u64 data) {
    switch (data_sel) {
    case 1: Store<u32>(address, u32(data)); break;
    case 2: Store<u64>(address, data); break;
    case 3: case 4: Store<u64>(address, Clock()); break;
    default: break;
    }
    if (int_sel) Platform::IrqC::Instance()->Signal(Platform::InterruptId::GfxEop);
    Common::NotifyGpuWrite();
}

bool TestVal(const u32* p, u32 raw) {
    const u32 value = raw & p[4], ref = p[3];
    switch (p[0] & 7) {
    case 1: return value < ref;
    case 2: return value <= ref;
    case 3: return value == ref;
    case 4: return value != ref;
    case 5: return value >= ref;
    case 6: return value > ref;
    default: return true;
    }
}

struct DeferredFence {
    u64 address;
    u32 data_sel;
    u64 data;
};

void FlushDeferredFor(std::vector<DeferredFence>* deferred, u64 addr) {
    if (!deferred || deferred->empty()) return;
    size_t keep = 0;
    for (size_t i = 0; i < deferred->size(); ++i) {
        const DeferredFence& f = (*deferred)[i];
        const u64 hi = f.address + (f.data_sel == 1 ? 4ull : 8ull);
        if (addr < hi && f.address < addr + 4) Fence(f.address, f.data_sel, 0, f.data);
        else (*deferred)[keep++] = f;
    }
    deferred->resize(keep);
}

bool ShouldDeferFence(u32 data_sel, u32 int_sel) {
    return !(int_sel || data_sel == 3 || data_sel == 4);
}

void Process(const u32* cmd, u64 dwords, std::vector<DeferredFence>* deferred = nullptr);
// One type-3 packet's effect outside the GPU; true: the rest of its buffer is not executed (a chained INDIRECT_BUFFER).
bool Execute(u32 header, const u32* p, u32 payload, std::vector<DeferredFence>* deferred = nullptr) {
    switch (header >> 8 & 0xff) {
    case IndirectBuffer:
        Process(reinterpret_cast<const u32*>(u64(p[0]) | u64(p[1] & 0xffff) << 32), p[2] & 0xfffff, deferred);
        return p[2] >> 20 & 1;
    case EventWriteEop: {
        const u64 addr = u64(p[1]) | u64(p[2] & 0xffff) << 32;
        const u32 data_sel = p[2] >> 29, int_sel = p[2] >> 24 & 3;
        const u64 data = u64(p[3]) | u64(p[4]) << 32;
        if (deferred && ShouldDeferFence(data_sel, int_sel)) deferred->push_back({addr, data_sel, data});
        else Fence(addr, data_sel, int_sel, data);
        break;
    }
    case ReleaseMem: {
        const u64 addr = u64(p[2]) | u64(p[3]) << 32;
        const u32 data_sel = p[1] >> 29, int_sel = p[1] >> 24 & 7;
        const u64 data = u64(p[4]) | u64(p[5]) << 32;
        if (deferred && ShouldDeferFence(data_sel, int_sel)) deferred->push_back({addr, data_sel, data});
        else Fence(addr, data_sel, int_sel, data);
        break;
    }
    case EventWriteEos:
        if ((p[2] >> 29) == 2) {
            Store<u32>(u64(p[1]) | u64(p[2] & 0xffff) << 32, p[3]);
            Common::NotifyGpuWrite();
        }
        break;
    case WriteData:
        if (const u32 dst = p[0] >> 8 & 0xf; (dst == 2 || dst == 5) && !(p[0] >> 16 & 1)) {
            std::memcpy(reinterpret_cast<void*>(u64(p[1]) | u64(p[2]) << 32), p + 3, (payload - 3) * 4);
            Common::NotifyGpuWrite();
        }
        break;
    case MemSemaphore: {  // u64 at the address: signal increments (or writes 1); wait spins until nonzero, then decrements
        const u64 addr = (u64(p[0]) & ~7ull) | (u64(p[1] & 0xFF) << 32);
        auto* sem = reinterpret_cast<u64*>(addr);
        if ((p[1] >> 29 & 7) == 6) {
            if (p[1] >> 20 & 1) Store<u64>(addr, 1);
            else std::atomic_ref(*sem).fetch_add(1, std::memory_order_release);
            Common::NotifyGpuWrite();
        } else if ((p[1] >> 29 & 7) == 7) {
            FlushDeferredFor(deferred, addr);
            u64 cur = std::atomic_ref(*sem).load(std::memory_order_acquire);
            while (!cur) {
                auto* const r = live.load(std::memory_order_acquire);
                const bool busy = r && !r->Retired();
                retire_pending.store(false, std::memory_order_release);
#ifdef _WIN32
                WaitOnAddress(sem, &cur, sizeof(cur), busy ? 1u : 2u);
#else
                Common::FutexWait(*reinterpret_cast<std::atomic<u64>*>(sem), cur, std::chrono::milliseconds(busy ? 1u : 2u));
#endif
                cur = std::atomic_ref(*sem).load(std::memory_order_acquire);
                if (!cur && retire_pending.exchange(false, std::memory_order_acq_rel)) continue;
            }
            std::atomic_ref(*sem).fetch_sub(1, std::memory_order_acq_rel);
        }
        break;
    }
    case WaitRegMem:
        if (p[0] >> 4 & 1) {
            const u64 addr = u64(p[1] & ~3u) | u64(p[2]) << 32;
            FlushDeferredFor(deferred, addr);
            u32 cur = Load(addr);
            if (!TestVal(p, cur)) {
                const auto t_wait = DiagNow();
                auto* const r = live.load(std::memory_order_acquire);
                wait_reg_mem_addr.store(addr, std::memory_order_release);
                // Flip labels are signaled directly by the guest EOP thread via NotifyWaitRegMem, and frame fences via
                // the timeline waiter; short fallback timeout handles sub-ns races or devices without timeline semaphores.
                do {
                    retire_pending.store(false, std::memory_order_release);
                    const bool busy = r && !r->Retired();
                    cur = Load(addr);
                    if (TestVal(p, cur)) break;
                    if (retire_pending.exchange(false, std::memory_order_acq_rel)) continue;
                    const u32 timeout_ms = busy ? 1u : 2u;  // bounds a wait on a label nothing notifies (written by the CPU)
#ifdef _WIN32
                    WaitOnAddress(reinterpret_cast<void*>(addr), &cur, sizeof(cur), timeout_ms);
#else
                    Common::FutexWait(*reinterpret_cast<std::atomic<u32>*>(addr), cur, std::chrono::milliseconds(timeout_ms));
#endif
                    cur = Load(addr);
                } while (!TestVal(p, cur));
                wait_reg_mem_addr.store(0, std::memory_order_release);
                FASTNATION_DIAG {
                    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_wait).count();
                    temp_waits.n++, temp_waits.ms += ms;
                    temp_waits.addr = addr, temp_waits.ref = p[3], temp_waits.fn = p[0] & 7;
                }
            }
        }
        break;
    case DmaData: {
        const u32 dst = p[0] >> 20 & 3, src = p[0] >> 29 & 3, bytes = p[5] & 0x1fffff;
        if ((dst != 0 && dst != 3) || (p[5] >> 26 & 3)) break;  // GDS or register address spaces
        auto* to = reinterpret_cast<u8*>(u64(p[3]) | u64(p[4]) << 32);
        if (src == 2)
            for (u32 i = 0; i + 4 <= bytes; i += 4) std::memcpy(to + i, p + 1, 4);
        else if (src != 1) std::memmove(to, reinterpret_cast<const void*>(u64(p[1]) | u64(p[2]) << 32), bytes);
        break;
    }
    case Nop:
        // PatchedFlip marker (sceGnmSubmitAndFlipCommandBuffers tail): the EOP flip registered for this surface fires.
        if (payload >= 1 && p[0] == 0x68750776u) NoteFlip(), Platform::IrqC::Instance()->Signal(Platform::InterruptId::GfxFlip);
        break;
    default: break;
    }
    return false;
}

void Process(const u32* cmd, u64 dwords, std::vector<DeferredFence>* deferred) {
    for (const u32* end = cmd + dwords; cmd < end;) {
        const u32 header = *cmd, type = header >> 30, payload = (header >> 16 & 0x3fff) + 1;
        if (type == 2) {
            ++cmd;
            continue;
        }
        const u32* p = cmd + 1;
        cmd += payload + 1;
        if (type != 3) continue;  // type 0 register writes
        if (S4::enabled) S4::Packet(header, p, payload);
        if (Execute(header, p, payload, deferred)) return;
    }
}

// ---- Renderer lifecycle, frame memory capture, and render pass ----
Gpu::Renderer* Renderer() {
    if (auto* r = live.load(std::memory_order_acquire); r || render_off) return r;
    const auto& vk = Vulkan::Get();
    if (!vk.device) return nullptr;
    auto r = std::make_unique<Gpu::Renderer>();
    std::string error;
    if (!r->Init(Gpu::External{vk.instance, vk.physical, vk.device, vk.queue, vk.family, &Vulkan::QueueMutex(), &vk.amd_depth_2x, vk.presentation}, error)) {
        Log("Renderer: " + error + "; the GPU stays null");
        render_off = true;
        return nullptr;
    }
    if (DebugEnabled()) Log(Gpu::PieceHash::UsesAes() ? "Renderer piece hash: AES-NI" : "Renderer piece hash: XXH3");
    r->SetAnisotropy(graphics.anisotropy);
    // Only SSAO has an output resolution gate. SSR uses its render target size.
    const auto& output = Resolutions[graphics.resolution];
    r->SetCoarseShading(output.width >= 2560 && output.height >= 1440);
    if (UsesNgx(graphics) && !Vulkan::Get().ngx) Log("DLAA/DLSS unavailable: the Vulkan device did not enable the NVIDIA NGX extensions");
    else if (graphics.anti_aliasing == AntiAliasing::Fsr && !Vulkan::Get().fsr)
        Log("FSR unavailable: the device needs Vulkan linear compute derivatives and separate depth/stencil layouts");
    else if (UsesTemporalAA(graphics)) r->SetTemporalAA(graphics);
#ifdef _WIN32
    GuestMemory::Install();
#endif
    r->SetTracker([p = r.get()](u64 lo, u64 hi) { return GuestMemory::Track(*p, lo, hi); });
    if (DebugEnabled())
        r->SetReadObserver([](u64 lo, u64 hi) {
            if (LiveBoom::Wanted(LiveBoom::kRaceGuard)) LiveBoom::NoteGpuRead(lo, hi);
        });
    r->SetReadback(GuestMemory::Store);
    r->SetFenceReady([] {
        {
            std::scoped_lock lk(queue_mutex);
            retire_pending.store(true, std::memory_order_relaxed);
        }
        queue_cv.notify_one();
        if (const u64 addr = wait_reg_mem_addr.load(std::memory_order_acquire)) NotifyWaitRegMem(addr);
    });
    live.store(r.get(), std::memory_order_release);
    return r.release();
}

// Guest memory handed to the renderer (regions, offer, deferred) and the DLAA camera it reads with the frame.
struct FrameMemory {
    std::vector<GuestMemory::Range> offer, regions, deferred;
    DlaaCapture::Snapshot dlaa_camera;
};

FrameMemory CaptureFrameMemory() {
    FrameMemory f;
    if (UsesTemporalAA(graphics)) f.dlaa_camera = DlaaCapture::TakeForSubmit();
    return f;
}

// Draws the frame and waits for it, so the fences and labels Process writes next follow the GPU's work.
void Render(Gpu::Renderer& r, const std::vector<std::pair<const u32*, u32>>& buffers, const FrameMemory& mem, Recorder::Frame& rec, u64 n,
            bool replay, bool dump_requested = false) {
    static std::vector<GuestMemory::Range> regions;
    const auto temp_t0 = DiagNow();
    if (!replay) RenderProbe::Begin(n, mem.regions);
    if (mem.regions != regions) GuestMemory::SetRegions(regions = mem.regions);
    if (!replay && LiveBoom::Wanted(LiveBoom::kEnabled)) {
        if (const u32 delay = LiveBoom::gpu_delay_us.load(std::memory_order_relaxed); delay > 0)
            Common::AccurateSleep(std::chrono::microseconds(std::min(delay, 50000u)), nullptr, false, false);
    }
    if (!replay) r.Retired();
    const u32 faults = GuestMemory::BeginFrame(r, mem.offer);
    const auto temp_t1 = DiagNow();
    // The chain is the submitted command buffers: 011A2AA0 submits the segments in chain order, and the game's commands
    // hold no INDIRECT_BUFFER (the renderer notes one; Process still follows it).
    std::vector<Gpu::Segment> chain(buffers.size());
    for (size_t i = 0; i < buffers.size(); ++i) chain[i] = {buffers[i].first, buffers[i].second};
    if (!replay) FASTNATION_DIAG {
        rec.faults = faults;
        rec.ms[0] = float(DiagMs(temp_t0, temp_t1));
        rec.ms[1] = float(DiagMs(temp_t1, std::chrono::steady_clock::now()));
        temp_render_ms[0] += rec.ms[0], temp_render_ms[1] += rec.ms[1];
    }
    auto& stats = r.GetStats();
    stats.replay = replay;
    if (!replay) FASTNATION_DIAG FrameDump::Begin(stats, dump_requested);
    const bool live_cap = replay || LiveFrame::Wanted(LiveFrame::kCapture);
    if (live_cap) LiveFrame::Begin(stats);
    if (UsesTemporalAA(graphics)) r.SetDlaaCamera(mem.dlaa_camera);
    if (LiveBoom::Wanted(LiveBoom::kRaceGuard)) LiveBoom::BeginGpuFrame(replay ? 0 : n);
    // Once Submit has staged the deferred arenas, the game may reset them (AwaitCopies).
    if (replay) {
        r.Submit(chain, [](u64 a, u64 n) -> const void* { return GuestMemory::Readable(a, n) ? reinterpret_cast<const void*>(a) : nullptr; }, mem.deferred, {});
    } else {
        r.Submit(chain, [](u64 a, u64 n) -> const void* { return GuestMemory::Readable(a, n) ? reinterpret_cast<const void*>(a) : nullptr; }, mem.deferred,
                 [n] {
                     LiveBoom::AfterStage(n);
                     copied.store(n, std::memory_order_release);
#ifdef _WIN32
                     WakeByAddressAll(&copied);
#else
                     Common::FutexWakeAll(&copied);
#endif
                 });
    }
    if (!replay) RenderProbe::End();
    if (live_cap) LiveFrame::End(r, stats);
    stats.replay = false;
    if (!replay) FASTNATION_DIAG {
        FrameDump::End(r, stats);
        for (const auto& notes = stats.notes; notes_logged < notes.size(); ++notes_logged) Log("Renderer: " + notes[notes_logged]);
        for (const auto& line : stats.report) Log("Renderer: " + line);  // TEMP diagnostics
        stats.report.clear();
        auto staged = mem.offer;
        staged.insert(staged.end(), mem.deferred.begin(), mem.deferred.end());
        FrameDump::Boom(stats, mem.regions, staged);
    }
}

// ---- Worker thread ----
void LogTempStats() {
    if (!DebugEnabled()) return;
    if (const auto now = std::chrono::steady_clock::now(); DiagMs(temp_t.since, now) < 1000 || !temp_t.frames) return;
    const double n = double(temp_t.frames);
    Log(std::format("TEMP gpu thread: {} frames/s; per frame idle {:.2f} render {:.2f} (record {:.2f} retire {:.2f}) process {:.2f} ms; "
                    "waits {:.2f}/frame {:.2f} ms/frame, last {:x} fn {} ref {:x} now {:x}; frame loop held for the copy {} times {:.2f} ms; "
                    "vblank loops {} flips {}; late copies {}",
                    temp_t.frames, temp_t.idle / n, temp_t.render / n, temp_t.record / n, temp_t.retire / n, temp_t.process / n,
                    temp_waits.n / n, temp_waits.ms / n, temp_waits.addr, temp_waits.fn, temp_waits.ref,
                    temp_waits.addr ? Load(temp_waits.addr) : 0, temp_held.exchange(0), temp_held_us.exchange(0) / 1000.0,
                    Libraries::VideoOut::temp_vblank_loops.exchange(0),
                    Libraries::VideoOut::temp_vblank_flips.exchange(0), temp_late.exchange(0)));
    const double* m = temp_render_ms;
    Log(std::format("TEMP render phases ms/frame: beginframe {:.2f} chain {:.2f} | setup {:.2f} walk {:.2f} blocks {:.2f} tail {:.2f} "
                    "xfer-submit {:.2f} fence {:.2f} readback {:.2f} submit {:.2f}; guest memory queries {}/s; GPU xfer {:.2f} copy {:.2f} "
                    "render {:.2f} readback-copy {:.2f} ms, staged {:.2f} MB, texture uploads {:.1f}",
                    m[0] / n, m[1] / n, m[2] / n, m[3] / n, m[4] / n, m[5] / n, m[6] / n, m[7] / n, m[8] / n, m[9] / n,
                    GuestMemory::temp_queries.exchange(0), m[10] / n, m[11] / n, m[12] / n, m[13] / n, m[14] / n, m[15] / n));
    if (auto* r = Renderer()) {
        const auto& s = r->GetStats();
        Log(std::format("TEMP vram MB: mirror {:.0f}, image blocks {:.0f} (free {:.0f}, targets {:.0f}, draining {:.0f}), dedicated images {:.0f}, device buffers {:.0f}, host buffers {:.0f}; {} guest textures held",
                        s.vram_mb[0], s.vram_mb[1], s.vram_mb[2], s.vram_mb[5], s.vram_mb[6], s.vram_mb[3], s.vram_mb[4], s.vram_mb[7], s.vram_textures));
    }
    std::fill(std::begin(temp_render_ms), std::end(temp_render_ms), 0.0);
    temp_t = {}, temp_waits = {};
}

void Run(const std::stop_token& token) {
    Common::SetCurrentThreadName("FASTNATION GPU");
    Cpu::Place(Cpu::Role::GpuThread);
    CpuProbe::Register(1);
    bool in_flight = false;  // the GPU may still run the last frame submitted
    for (;;) {
        std::function<void()> submit;
        bool do_retire = false;
        const auto t_wait = DiagNow();
        {
            std::unique_lock lock(queue_mutex);
            const auto ready = [] { return !submits.empty() || retire_pending.load(std::memory_order_acquire); };
            auto* const cur_r = live.load(std::memory_order_acquire);
            // Event-driven via the Vulkan timeline waiter when supported; 1 ms poll fallback otherwise.
            while (in_flight && cur_r && !cur_r->HasTimelineWaiter() &&
                   !queue_cv.wait_for(lock, token, std::chrono::milliseconds(1), ready) && !token.stop_requested()) {
                lock.unlock();
                in_flight = !cur_r->Retired();
                lock.lock();
            }
            if (!queue_cv.wait(lock, token, ready)) {
                gpu_stopped.store(true, std::memory_order_release);  // under queue_mutex: no submit can be queued after this
                lock.unlock();
                if (cur_r) cur_r->Retired();
                LiveFrame::Shutdown();
                LiveBoom::Shutdown();
                return;
            }
            if (!submits.empty()) {
                submit = std::move(submits.front());
                submits.pop_front();
                retire_pending.store(false, std::memory_order_relaxed);
            } else {
                do_retire = retire_pending.exchange(false, std::memory_order_acq_rel);
            }
        }
        FASTNATION_DIAG temp_t.idle += DiagMs(t_wait, std::chrono::steady_clock::now());
        if (do_retire) {
            if (auto* const r = live.load(std::memory_order_acquire)) in_flight = !r->Retired();
            continue;
        }
        submit();
        in_flight = live.load(std::memory_order_acquire) != nullptr;
        LogTempStats();
    }
}
} // namespace

// ---- Lifecycle and submission ----
void Configure(Config& config) {
    // Decide before patching the guest resolution and MSAA, so a missing DLL leaves native rendering intact.
    if (config.anti_aliasing == AntiAliasing::Fsr && !Gpu::Renderer::LoadFsr()) config.anti_aliasing = AntiAliasing::None;
    graphics = config;
}

void Start() {
    CpuProbe::Start();
    gpu_thread = std::jthread(Run);
    if (S4::enabled) S4::Start();
}

// A frame's cost, from the controller read to the GPU's end, picks the reserve: with `reserve` frames ahead of it, a frame
// has reserve + 1 periods until its flip. One more at a missed flip or two frames in 64 within 0.75 ms of it, one less
// after 64 that would have 1.5 ms to spare.
void FrameCost(std::chrono::nanoseconds cost) {
    static std::mutex mutex;  // the timeline waiter or the GPU thread
    static u64 slow = ~0ull, tight = ~0ull;
    std::scoped_lock lock(mutex);
    const s64 ns = cost.count(), period = FramePeriodNs(graphics.fps);
    const u32 reserve = queue_reserve.load(std::memory_order_relaxed);
    const bool missed = ns >= period * (reserve + 1);
    slow = slow << 1 | u64(ns > period * (reserve + 1) - 750'000);
    tight = tight << 1 | u64(ns > period * reserve - 1'500'000);
    u32 next = reserve;
    if (missed || std::popcount(slow) >= 2) next = std::min(reserve + 1, 2u);
    else if (reserve && !tight) next = reserve - 1;
    if (next != reserve) slow = 0, tight = ~0ull, queue_reserve.store(next, std::memory_order_relaxed);
    LatencyProbe::Cost(ns, next);
}

void Submit(std::span<const u32* const> buffers, std::span<const u32> dwords) {
    CpuProbe::Register(0);
    std::vector<std::pair<const u32*, u32>> copy(buffers.size());
    for (size_t i = 0; i < buffers.size(); ++i) copy[i] = {buffers[i], dwords[i]};
    FrameMemory mem = render_off ? FrameMemory{} : CaptureFrameMemory();
    const u64 hold_id = submitted.load(std::memory_order_relaxed) + 1;
    if (LiveBoom::Wanted(LiveBoom::kEnabled))
        LiveBoom::BeforeSubmit(hold_id, copy, {}, {}, {}, mem.regions);
    bool dump_requested = false;
    if (LiveFrame::Wanted(LiveFrame::kFrozen | LiveFrame::kDumpRequested)) {
        dump_requested = LiveFrame::Hold(hold_id, [&] {
            std::mutex dm;
            std::condition_variable dcv;
            bool done = false;
            {
                std::scoped_lock lock(queue_mutex);
                if (gpu_stopped.load(std::memory_order_acquire)) return;
                submits.emplace_back([&] {
                    if (auto* r = Renderer()) {
                        Recorder::Frame dummy{};
                        Render(*r, copy, mem, dummy, hold_id, true);
                    }
                    std::scoped_lock lk(dm);
                    done = true;
                    // The waiter can destroy dcv as soon as it reacquires dm and sees done.
                    dcv.notify_one();
                });
            }
            queue_cv.notify_one();
            std::unique_lock lk(dm);
            dcv.wait(lk, [&] { return done; });
        });
    }
    const u64 n = submitted.fetch_add(1, std::memory_order_relaxed) + 1, t_submit = DebugEnabled() ? Clock() : 0;
    BegunFrame frame = std::exchange(begun, {});
    if (frame.start != std::chrono::steady_clock::time_point{}) frame.number = ++begun_frames;
    submitted_frames[n % submitted_frames.size()] = frame;
    const u64 reflex_frame = Presenter::EndSimulation(frame.reflex);
    LatencyProbe::Submit(n, frame.start);
    const Recorder::GameThread game = DebugEnabled() ? Recorder::SampleGameThread() : Recorder::GameThread{};
    const u64 t_captured = DebugEnabled() ? Clock() : 0;
    { std::scoped_lock lock(queue_mutex);
      submits.emplace_back([copy = std::move(copy), mem = std::move(mem), n, t_submit, t_captured, game, reflex_frame, dump_requested, frame] {
          const auto t0 = DiagNow();
          static Recorder::Frame unrecorded;  // the frame recorder's record, outside a debug run: written only in one
          Recorder::Frame& rec = DebugEnabled() ? Recorder::frames.Next() : unrecorded;
          FASTNATION_DIAG {
              rec.n = n, rec.submit = t_submit, rec.captured = t_captured, rec.game = game, rec.start = Clock();
              if (submitted.load(std::memory_order_relaxed) > n) temp_late.fetch_add(1, std::memory_order_relaxed);
          }
          processing = n;
          Presenter::BeginRender(reflex_frame);
          Gpu::Renderer* const r = Renderer();
          const std::vector<const u32*>* effects = nullptr;  // the renderer's walk collected the packets Process executes
          if (r) {
              Render(*r, copy, mem, rec, n, false, dump_requested);
              if (frame.number) r->DeferRetirement([start = frame.start] { FrameCost(std::chrono::steady_clock::now() - start); });
              effects = S4::enabled ? nullptr : r->Effects();
              FASTNATION_DIAG {
                  const auto& s = r->GetStats();
                  temp_t.record += s.record_ms, temp_t.retire += s.gpu_ms;
                  CpuProbe::Frame(n);
                  for (int k = 0; k < 14; ++k) temp_render_ms[2 + k] += s.temp_ms[k], rec.ms[2 + k] = float(s.temp_ms[k]);
                  static u64 draws_seen = 0, queries_seen = 0;
                  const u64 q = GuestMemory::temp_queries.load(std::memory_order_relaxed);  // zeroed each second by the per-second line
                  rec.compiles = s.compiles, rec.compile_waits = s.compile_waits, rec.binds = s.binds, rec.evicts = s.evicts;
                  rec.compile_wait_ms = s.compile_wait_ms, rec.bind_ms = s.bind_ms, rec.evict_ms = s.evict_ms, rec.reaped = s.reaped, rec.reap_max_ms = s.reap_max_ms;
                  rec.draws = u32(s.draws - draws_seen), rec.queries = u32(q >= queries_seen ? q - queries_seen : q);
                  draws_seen = s.draws, queries_seen = q;
                  for (const auto& c : s.compiled) {
                      auto& x = Recorder::compiles.Next();
                      x = {n, c.prog, c.key, c.stage, c.changed, c.slot, c.us};
                      std::copy_n(c.was, 2, x.was), std::copy_n(c.now, 2, x.now);
                      Recorder::compiles.Commit();
                  }
              }
          } else {
              LiveBoom::AfterStage(n);
              copied.store(n, std::memory_order_release);
#ifdef _WIN32
              WakeByAddressAll(&copied);
#else
              Common::FutexWakeAll(&copied);
#endif
          }
          Presenter::EndRender(reflex_frame);
          const auto t1 = DiagNow();
          FASTNATION_DIAG rec.rendered = Clock();
          const auto waits = temp_waits;
          std::vector<DeferredFence> deferred_fences;
          auto* const defer = r ? &deferred_fences : nullptr;
          if (effects)
              for (const u32* h : *effects) Execute(*h, h + 1, (*h >> 16 & 0x3fff) + 1, defer);
          else
              for (auto [dcb, size] : copy) Process(dcb, size, defer);
          if (r && !deferred_fences.empty()) {
              r->DeferRetirement([fences = std::move(deferred_fences)] {
                  for (const DeferredFence& f : fences) Fence(f.address, f.data_sel, 0, f.data);
              });
          }
          FASTNATION_DIAG {
              rec.label_waits = u32(temp_waits.n - waits.n), rec.label_wait_ms = float(temp_waits.ms - waits.ms), rec.processed = Clock();
              Recorder::frames.Commit();
              temp_t.render += DiagMs(t0, t1), temp_t.process += DiagMs(t1, std::chrono::steady_clock::now()), ++temp_t.frames;
          }
          if (S4::enabled) S4::Arm();
      }); }
    queue_cv.notify_one();
}

void NotifyWaitRegMem(u64 address) {
    if (!address) return;
#ifdef _WIN32
    WakeByAddressAll(reinterpret_cast<void*>(address));
#else
    Common::FutexWakeAll(reinterpret_cast<std::atomic<u32>*>(address));
#endif
}

void AwaitCopies() {
    // The reset takes the last submit's arenas.
    const u64 n = submitted.load(std::memory_order_acquire);
    if (!n) return;
    if (copied.load(std::memory_order_acquire) >= n) return;
    const auto start = std::chrono::steady_clock::now();
    const auto deadline = start + std::chrono::seconds(10);
    for (u64 done; (done = copied.load(std::memory_order_acquire)) < n;) {
        const auto remaining = deadline - std::chrono::steady_clock::now();
        if (remaining <= std::chrono::steady_clock::duration::zero()) {  // the copy needs nothing from the game thread
            Log(std::format("GPU thread: submit {} not copied after 10 s (copied {}); the frame loop goes on", n, copied.load()));
            break;
        }
#ifdef _WIN32
        WaitOnAddress(&copied, &done, sizeof(done), DWORD(std::chrono::ceil<std::chrono::milliseconds>(remaining).count()));
#else
        Common::FutexWait(copied, done, remaining);
#endif
    }
    FASTNATION_DIAG temp_held.fetch_add(1, std::memory_order_relaxed),
        temp_held_us.fetch_add(u64(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count()), std::memory_order_relaxed);
}

// The frames finish ahead of their flips.
static bool QueueLimited() { return std::popcount(early_flips.load(std::memory_order_relaxed)) >= 30; }
static void LimitQueue(u64 ahead) {  // the frames before the one about to begin
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);  // a frame without a flip
    for (u64 done; (done = flipped.load(std::memory_order_acquire));) {
        const u32 reserve = queue_reserve.load(std::memory_order_relaxed);
        if (ahead <= done + reserve) return;
        if (reserve == 2 && !QueueLimited()) return;  // the CPU or the GPU is the limit: keep them busy
        const auto remaining = deadline - std::chrono::steady_clock::now();
        if (remaining <= std::chrono::steady_clock::duration::zero()) {
            queue_reserve.store(2, std::memory_order_relaxed), early_flips.store(0, std::memory_order_relaxed);
            return;
        }
#ifdef _WIN32
        WaitOnAddress(&flipped, &done, sizeof(done), DWORD(std::chrono::ceil<std::chrono::milliseconds>(remaining).count()));
#else
        Common::FutexWait(flipped, done, remaining);
#endif
    }
}
void BeginFrame() {
    LimitQueue(begun_frames);
    const u64 reflex = Presenter::BeginFrame(QueueLimited());
    begun = {0, reflex, std::chrono::steady_clock::now()};
}
void FlipTaken(u64 submit, bool early) {
    early_flips.store(early_flips.load(std::memory_order_relaxed) << 1 | u32(early), std::memory_order_relaxed);
    const u64 frame = submitted_frames[submit % submitted_frames.size()].number;
    if (!frame) return;
    flipped.store(frame, std::memory_order_release);
#ifdef _WIN32
    WakeByAddressAll(&flipped);
#else
    Common::FutexWakeAll(&flipped);
#endif
}
u64 FlipSubmit() { return eop_submit.load(std::memory_order_acquire); }
u64 FlipWork() { return eop_work.load(std::memory_order_acquire); }

// ---- Display ----
bool DisplaySurface(u64 address, Gpu::Surface& out) {
    auto* r = live.load(std::memory_order_acquire);
    return r && address && r->FindTarget(address, out);
}

int WaitRendererIdle() {
    auto* r = live.load(std::memory_order_acquire);
    return r ? int(r->WaitQueuesIdle()) : 0;
}

// ---- Video frame state ----
void TraceDecodedVideo(u64 address, u32 width, u32 height, u64 tag) {
    for (auto& slot : VideoVersions::slots) {
        u64 current = slot.address.load(std::memory_order_acquire);
        if (current != address && (current != 0 || !slot.address.compare_exchange_strong(current, address))) continue;
        slot.chroma.store(address + u64(Common::AlignUp(width, 64u)) * Common::AlignUp(height, 16u), std::memory_order_relaxed);
        const u64 serial = VideoVersions::next_serial.fetch_add(1, std::memory_order_relaxed) + 1;
        slot.serial.store(serial, std::memory_order_release);
        if (VideoTrace::Enabled()) VideoTrace::Add(VideoTrace::Decoded, {Clock(), address, serial, tag, 0, width, height, 0});
        break;
    }
}

void TraceVideoTexture(u64 address, u64 frame, u32 flags) {
    if (!VideoTrace::Enabled()) return;
    bool chroma = false;
    if (const u64 serial = VideoVersions::Serial(address, &chroma))
        VideoTrace::Add(VideoTrace::Textures, {Clock(), address, serial, frame, chroma ? 4u : 3u, 0, 0, flags});
}

u64 VideoFrameVersion(u64 address) { return VideoVersions::Serial(address); }

void ResetVideoFrameVersions() {
    for (auto& slot : VideoVersions::slots) {
        slot.serial.store(0, std::memory_order_release);
        slot.address.store(0, std::memory_order_release);
    }
}

bool CinematicActive() { return cinematic_active.load(std::memory_order_acquire); }

} // namespace Fastnation::GpuThread
