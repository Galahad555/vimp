#include "pose_hook.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <intrin.h>
#endif

namespace vimp::pose {

namespace {

// RVAs in game build 1.0.2.1 and the bytes each one must start with.
constexpr uint64_t kDriversJob = 0x048B3530;
constexpr uint8_t kDriversPrologue[19] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57,
                                          0x55, 0x53, 0x48, 0x81, 0xEC, 0xC8, 0x00, 0x00, 0x00};
constexpr uint64_t kHandleToPed = 0x0526E340;
constexpr uint8_t kHandleToPedPrologue[6] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8};
constexpr uint64_t kSkeletonOf = 0x04E258A0;
constexpr uint8_t kSkeletonOfPrologue[9] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xCE, 0xE8};

// Job fields (read from the job's own code): +0x28 animation frame (floats),
// +0x40 -> +0x40 skeleton, +0x48 -> [0] + 0x20 bone records (12 bytes each:
// u16 channel of position, rotation, scale; counted in floats, top bit = none).
// Skeleton: +0x1D8 bone count, +0x18 -> +0x40 parent index per bone (i16).
constexpr std::size_t kMaxBones = kMaxPoseBones;
constexpr uint32_t kMaxRigBones = 1024;
constexpr int kMaxCopies = 16;
constexpr int kPosBones = 3;   // the first bones also carry a position (hips height, crouch)

struct RawBone {
    uint16_t index;
    uint8_t has_pos;
    float q[4];
    float p[3];
};

struct Shared {
    std::atomic_flag lock = ATOMIC_FLAG_INIT;
    void* skel = nullptr;
    int count = 0;
    RawBone bones[kMaxBones];
    bool fresh = false;
};

void lock(std::atomic_flag& f)
{
    while (f.test_and_set(std::memory_order_acquire)) {
    }
}
void unlock(std::atomic_flag& f) { f.clear(std::memory_order_release); }

std::atomic<bool> g_installed{false};
[[maybe_unused]] uint64_t g_base = 0;
[[maybe_unused]] uint8_t* g_target = nullptr;
[[maybe_unused]] uint8_t* g_tramp = nullptr;
using JobFn = uint64_t (*)(void*, void*, void*, void*);
std::atomic<JobFn> g_original{nullptr};

std::atomic<void*> g_local{nullptr};
Shared g_capture;                       // the local pose, filled by the hook
std::atomic<void*> g_copy_skel[kMaxCopies];
Shared g_copies[kMaxCopies];

std::atomic<uint64_t> g_calls{0}, g_local_hits{0}, g_copy_writes{0}, g_faults{0};

[[maybe_unused]] bool all_ones(const float* f)
{
    uint32_t u[4];
    std::memcpy(u, f, 16);
    return u[0] == 0xFFFFFFFFu && u[1] == 0xFFFFFFFFu && u[2] == 0xFFFFFFFFu && u[3] == 0xFFFFFFFFu;
}

#if defined(_WIN32)
// Reads the bones the animation set (rotation channel filled before the job).
int seh_capture(const uint8_t* frame, const uint8_t* recs, uint32_t count, RawBone* out)
{
    int n = 0;
    __try {
        const auto* f = reinterpret_cast<const float*>(frame);
        for (uint32_t b = 0; b < count && n < static_cast<int>(kMaxBones); ++b) {
            const uint8_t* rec = recs + 12 * b;
            const uint16_t rot = *reinterpret_cast<const uint16_t*>(rec + 2);
            if (rot & 0x8000)
                continue;
            const float* q = f + (rot & 0x7FFF);
            if (all_ones(q))
                continue;   // not set by the animation (a driven bone, worked out later)
            RawBone& o = out[n++];
            o.index = static_cast<uint16_t>(b);
            std::memcpy(o.q, q, 16);
            o.has_pos = 0;
            if (b < kPosBones) {
                const uint16_t pos = *reinterpret_cast<const uint16_t*>(rec);
                if (!(pos & 0x8000) && !all_ones(f + (pos & 0x7FFF))) {
                    std::memcpy(o.p, f + (pos & 0x7FFF), 12);
                    o.has_pos = 1;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ++g_faults;
        return -1;
    }
    return n;
}

// Writes received bones into a copy's frame, where its own animation would be.
bool seh_write(uint8_t* frame, const uint8_t* recs, uint32_t count, const RawBone* in, int n)
{
    __try {
        auto* f = reinterpret_cast<float*>(frame);
        for (int i = 0; i < n; ++i) {
            const RawBone& b = in[i];
            if (b.index >= count)
                continue;
            const uint8_t* rec = recs + 12 * b.index;
            const uint16_t rot = *reinterpret_cast<const uint16_t*>(rec + 2);
            if (!(rot & 0x8000))
                std::memcpy(f + (rot & 0x7FFF), b.q, 16);
            if (b.has_pos) {
                const uint16_t pos = *reinterpret_cast<const uint16_t*>(rec);
                if (!(pos & 0x8000))
                    std::memcpy(f + (pos & 0x7FFF), b.p, 12);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ++g_faults;
        return false;
    }
    return true;
}

bool seh_job_fields(void* job, uint8_t*& frame, void*& skel, const uint8_t*& recs, uint32_t& count)
{
    __try {
        const auto* j = static_cast<const uint8_t*>(job);
        frame = *reinterpret_cast<uint8_t* const*>(j + 0x28);
        const auto* a = *reinterpret_cast<const uint8_t* const*>(j + 0x40);
        skel = a ? *reinterpret_cast<void* const*>(a + 0x40) : nullptr;
        const auto* b = *reinterpret_cast<const uint8_t* const*>(j + 0x48);
        const auto* m = b ? *reinterpret_cast<const uint8_t* const*>(b) : nullptr;
        recs = m ? m + 0x20 : nullptr;
        count = skel ? *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(skel) + 0x1D8) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ++g_faults;
        return false;
    }
    return frame && skel && recs && count > 0 && count <= kMaxRigBones;
}

uint64_t job_detour(void* job, void* a2, void* a3, void* a4)
{
    ++g_calls;
    uint8_t* frame = nullptr;
    void* skel = nullptr;
    const uint8_t* recs = nullptr;
    uint32_t count = 0;
    if (seh_job_fields(job, frame, skel, recs, count)) {
        if (skel == g_local.load(std::memory_order_relaxed)) {
            RawBone tmp[kMaxBones];
            const int n = seh_capture(frame, recs, count, tmp);
            if (n > 0) {
                ++g_local_hits;
                lock(g_capture.lock);
                std::memcpy(g_capture.bones, tmp, sizeof(RawBone) * static_cast<std::size_t>(n));
                g_capture.count = n;
                g_capture.fresh = true;
                unlock(g_capture.lock);
            }
        } else {
            for (int i = 0; i < kMaxCopies; ++i) {
                if (g_copy_skel[i].load(std::memory_order_relaxed) != skel)
                    continue;
                RawBone tmp[kMaxBones];
                lock(g_copies[i].lock);
                const int n = g_copies[i].skel == skel ? g_copies[i].count : 0;
                if (n > 0)
                    std::memcpy(tmp, g_copies[i].bones, sizeof(RawBone) * static_cast<std::size_t>(n));
                unlock(g_copies[i].lock);
                if (n > 0 && seh_write(frame, recs, count, tmp, n))
                    ++g_copy_writes;
                break;
            }
        }
    }
    return g_original.load(std::memory_order_relaxed)(job, a2, a3, a4);
}

bool seh_read(const void* p, void* out, std::size_t n)
{
    __try {
        std::memcpy(out, p, n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

void* seh_skeleton_of(uint64_t lo, uint64_t hi)
{
    using HandleToPed = void* (*)(const uint64_t*);
    using SkeletonOf = void* (*)(void*);
    alignas(16) uint64_t h[2] = {lo, hi};
    __try {
        void* ped = reinterpret_cast<HandleToPed>(g_base + kHandleToPed)(h);
        if (!ped)
            return nullptr;
        return reinterpret_cast<SkeletonOf>(g_base + kSkeletonOf)(ped);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ++g_faults;
        return nullptr;
    }
}

uint32_t seh_rig(const uint8_t* skel)
{
    __try {
        const uint32_t count = *reinterpret_cast<const uint32_t*>(skel + 0x1D8);
        if (count == 0 || count > kMaxRigBones)
            return 0;
        const auto* a = *reinterpret_cast<const uint8_t* const*>(skel + 0x18);
        const auto* parents = a ? *reinterpret_cast<const int16_t* const*>(a + 0x40) : nullptr;
        uint32_t h = 2166136261u;   // FNV-1a over the count and the parent of every bone
        auto mix = [&h](uint32_t v) {
            for (int i = 0; i < 4; ++i) {
                h ^= (v >> (8 * i)) & 0xFF;
                h *= 16777619u;
            }
        };
        mix(count);
        if (parents)
            for (uint32_t b = 0; b < count; ++b)
                mix(static_cast<uint16_t>(parents[b]));
        return h ? h : 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ++g_faults;
        return 0;
    }
}
#endif

} // namespace

bool install(uint64_t image_base, uint64_t image_size, std::string& err)
{
#if defined(_WIN32)
    if (g_installed)
        return true;
    if (!image_base || image_size < kHandleToPed + 64) {
        err = "no game image";
        return false;
    }
    g_base = image_base;
    auto check = [&](uint64_t rva, const uint8_t* want, std::size_t n, const char* what) {
        uint8_t got[32] = {};
        if (!seh_read(reinterpret_cast<const void*>(image_base + rva), got, n) || std::memcmp(got, want, n) != 0) {
            err = std::string("unexpected code at ") + what + " (another game build?)";
            return false;
        }
        return true;
    };
    if (!check(kDriversJob, kDriversPrologue, sizeof kDriversPrologue, "the bone job") ||
        !check(kHandleToPed, kHandleToPedPrologue, sizeof kHandleToPedPrologue, "the ped lookup") ||
        !check(kSkeletonOf, kSkeletonOfPrologue, sizeof kSkeletonOfPrologue, "the skeleton lookup"))
        return false;
    g_target = reinterpret_cast<uint8_t*>(image_base + kDriversJob);
    if (reinterpret_cast<uintptr_t>(g_target) & 15) {
        err = "bone job not 16-byte aligned";
        return false;
    }
    // Trampoline: the 19 bytes we take over (pushes and sub rsp: nothing
    // position dependent), then a jump back right after them.
    g_tramp = static_cast<uint8_t*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_tramp) {
        err = "no memory for the trampoline";
        return false;
    }
    std::memcpy(g_tramp, kDriversPrologue, 19);
    const uint8_t jmp[6] = {0xFF, 0x25, 0, 0, 0, 0};   // jmp [rip+0]
    const uint64_t back = reinterpret_cast<uint64_t>(g_target) + 19;
    std::memcpy(g_tramp + 19, jmp, 6);
    std::memcpy(g_tramp + 25, &back, 8);
    FlushInstructionCache(GetCurrentProcess(), g_tramp, 64);
    g_original = reinterpret_cast<JobFn>(g_tramp);

    // The jump to our code takes 14 bytes. The first 16 are swapped in one
    // atomic 16-byte write, so another thread sees either all old or all new
    // bytes; bytes 14..18 are then never run (the trampoline returns at 19).
    uint8_t patch[16];
    const uint64_t to = reinterpret_cast<uint64_t>(&job_detour);
    std::memcpy(patch, jmp, 6);
    std::memcpy(patch + 6, &to, 8);
    patch[14] = kDriversPrologue[14];
    patch[15] = kDriversPrologue[15];
    DWORD old = 0;
    if (!VirtualProtect(g_target, 16, PAGE_EXECUTE_READWRITE, &old)) {
        err = "cannot unprotect the bone job";
        return false;
    }
    alignas(16) int64_t expect[2];
    std::memcpy(expect, kDriversPrologue, 16);
    int64_t hi = 0, lo = 0;
    std::memcpy(&lo, patch, 8);
    std::memcpy(&hi, patch + 8, 8);
    const bool ok = _InterlockedCompareExchange128(reinterpret_cast<volatile long long*>(g_target), hi, lo,
                                                   reinterpret_cast<long long*>(expect)) != 0;
    VirtualProtect(g_target, 16, old, &old);
    FlushInstructionCache(GetCurrentProcess(), g_target, 16);
    if (!ok) {
        err = "the bone job changed while hooking";
        return false;
    }
    g_installed = true;
    return true;
#else
    (void)image_base;
    (void)image_size;
    err = "pose copy needs Windows";
    return false;
#endif
}

void uninstall()
{
#if defined(_WIN32)
    if (!g_installed)
        return;
    g_local = nullptr;
    for (auto& s : g_copy_skel)
        s = nullptr;
    DWORD old = 0;
    if (VirtualProtect(g_target, 16, PAGE_EXECUTE_READWRITE, &old)) {
        alignas(16) int64_t cur[2];
        std::memcpy(cur, g_target, 16);
        int64_t lo = 0, hi = 0;
        std::memcpy(&lo, kDriversPrologue, 8);
        std::memcpy(&hi, kDriversPrologue + 8, 8);
        _InterlockedCompareExchange128(reinterpret_cast<volatile long long*>(g_target), hi, lo,
                                       reinterpret_cast<long long*>(cur));
        VirtualProtect(g_target, 16, old, &old);
        FlushInstructionCache(GetCurrentProcess(), g_target, 16);
    }
    // The trampoline stays: a worker thread may still be inside it.
    g_installed = false;
#endif
}

bool installed() { return g_installed; }

void* skeleton_of(EntityRef ped)
{
#if defined(_WIN32)
    if (!g_installed || !ped.valid())
        return nullptr;
    return seh_skeleton_of(ped.lo, ped.hi);
#else
    (void)ped;
    return nullptr;
#endif
}

uint32_t rig_of(void* skeleton)
{
#if defined(_WIN32)
    return skeleton ? seh_rig(static_cast<const uint8_t*>(skeleton)) : 0;
#else
    (void)skeleton;
    return 0;
#endif
}

namespace {
uint32_t g_local_rig = 0;
}

void set_local(void* skeleton, uint32_t rig)
{
    g_local_rig = rig;
    g_local.store(skeleton, std::memory_order_relaxed);
}

bool take_local(IGame::Pose& out)
{
    RawBone tmp[kMaxBones];
    lock(g_capture.lock);
    const bool fresh = g_capture.fresh;
    const int n = g_capture.count;
    if (fresh)
        std::memcpy(tmp, g_capture.bones, sizeof(RawBone) * static_cast<std::size_t>(n));
    g_capture.fresh = false;
    unlock(g_capture.lock);
    if (!fresh)
        return false;
    out.rig = g_local_rig;
    out.bones.resize(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        PoseBone& b = out.bones[static_cast<std::size_t>(i)];
        b.index = tmp[i].index;
        std::memcpy(b.q, tmp[i].q, 16);
        b.has_pos = tmp[i].has_pos != 0;
        std::memcpy(b.p, tmp[i].p, 12);
    }
    return true;
}

void set_copy(void* skeleton, const IGame::Pose& pose)
{
    if (!skeleton)
        return;
    int slot = -1;
    for (int i = 0; i < kMaxCopies; ++i)
        if (g_copy_skel[i].load(std::memory_order_relaxed) == skeleton) {
            slot = i;
            break;
        }
    if (slot < 0)
        for (int i = 0; i < kMaxCopies; ++i)
            if (!g_copy_skel[i].load(std::memory_order_relaxed)) {
                slot = i;
                break;
            }
    if (slot < 0)
        return;
    Shared& s = g_copies[slot];
    const int n = static_cast<int>(std::min(pose.bones.size(), kMaxBones));
    lock(s.lock);
    s.skel = skeleton;
    s.count = n;
    for (int i = 0; i < n; ++i) {
        const PoseBone& b = pose.bones[static_cast<std::size_t>(i)];
        s.bones[i].index = b.index;
        std::memcpy(s.bones[i].q, b.q, 16);
        s.bones[i].has_pos = b.has_pos ? 1 : 0;
        std::memcpy(s.bones[i].p, b.p, 12);
    }
    unlock(s.lock);
    g_copy_skel[slot].store(skeleton, std::memory_order_relaxed);
}

void clear_copy(void* skeleton)
{
    if (!skeleton)
        return;
    for (int i = 0; i < kMaxCopies; ++i) {
        if (g_copy_skel[i].load(std::memory_order_relaxed) != skeleton)
            continue;
        g_copy_skel[i].store(nullptr, std::memory_order_relaxed);
        lock(g_copies[i].lock);
        g_copies[i].skel = nullptr;
        g_copies[i].count = 0;
        unlock(g_copies[i].lock);
    }
}

std::string stats()
{
    char b[160];
    std::snprintf(b, sizeof b, "pose hook: %llu jobs, %llu local captures, %llu copy writes, %llu faults",
                  static_cast<unsigned long long>(g_calls.load()), static_cast<unsigned long long>(g_local_hits.load()),
                  static_cast<unsigned long long>(g_copy_writes.load()),
                  static_cast<unsigned long long>(g_faults.load()));
    return b;
}

} // namespace vimp::pose
