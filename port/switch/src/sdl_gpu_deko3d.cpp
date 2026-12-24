// reSOT (Switch): the subset of SDL3's GPU API that the native NV2A renderer
// (port/third_party/xboxrecomp/src/kernel/nv2a_hw_native.inc) uses, on deko3d.
//
// The renderer is the one Windows (Vulkan, D3D12) and Android (Vulkan) run;
// it is not changed. It hands this layer SPIR-V shaders (built from the shared
// HLSL at build time, or translated from guest vertex programs at run time)
// in SDL's Vulkan resource layout, and records SDL command buffers. Here:
//
//   shaders     SPIR-V -> GLSL 4.60 (SPIRV-Cross) -> DKSH (uam), the path of
//               street2-nx's deko3d renderer (dk_glsl.cpp). SDL's sets become
//               deko3d's per-stage slots: uniform buffer b -> slot b, texture
//               (combined with its sampler) t -> slot t. The DKSH is cached in
//               shadercache/ on the SD card, keyed by the GLSL text.
//   pipelines   immutable deko3d state blocks, bound as a whole.
//   memory      chunked heaps of DkMemBlocks: images, buffers, transfers and
//               shader code; frees wait for the GPU to finish the command
//               buffers that were recorded before them.
//   ordering    SDL's implicit hazards as deko3d barriers: fragments and the
//               image cache at each render pass, everything after a copy pass
//               (street2-nx's DekoBackend::Hazard policy), descriptors and
//               shader code when new ones were written.
//   swapchain   three RGBA8 images on the applet's default NWindow, presented
//               with the command buffer that acquired one; recreated when the
//               console docks or undocks.
//   queries     occlusion counts for retail (RESOT_GetVulkanQueryAPI): two
//               SamplesPassed reports per query, the difference read after the
//               command buffer's fence.
//
// The device answers to the driver name "vulkan": the renderer's Vulkan
// policies (SPIR-V, specialisation constants, layouts) are the ones this layer
// implements.

#include <SDL3/SDL.h>
#include <deko3d.h>
#include <switch.h>
extern "C" { volatile unsigned g_resot_nx_presents; }

#include <spirv_glsl.hpp>
#include <uam_api.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <condition_variable>
#include <pthread.h>
#include <functional>
#include <cstdarg>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <cstdlib>

// The host's one log stream (compat/switch_prelude.h), shared by all threads.
extern "C" FILE* resot_log;
#define RESOT_ERR (resot_log ? resot_log : stderr)

extern "C" {
#include "resot_gpu_query.h"
void resot_sdl_log(const char* text);
void xa2_shutdown(void);
unsigned resot_nx_window_epoch(SDL_Window* w);
}

namespace {

void Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::fprintf(RESOT_ERR, "[deko3d] ");
    std::vfprintf(RESOT_ERR, fmt, ap);
    std::fprintf(RESOT_ERR, "\n");
    va_end(ap);
}

// A GPU that stops (a faulted command, a bad address) freezes the whole
// console: the system's own screen shares it. Never wait on it forever: a wait
// longer than this, or a queue in an error state, logs and ends rePOP, which
// releases the GPU channel and gives the console back.
constexpr int64_t kGpuStallNs = 3000000000ll;

// The last GPU commands recorded, for the log when the GPU faults: on the
// console a fault ends in deko3d's abort with nothing said about which
// command it was, and Ryujinx does not fault where the hardware does.
// Per-frame work counts for the perf line: what the GPU is asked to do, so a
// console frame that takes 110 ms on the GPU can be pinned on a kind of work.
struct GpuStats {
    std::atomic<uint32_t> passes{0}, copy_passes{0}, draws{0}, full_barriers{0}, frag_barriers{0},
        l2_flushes{0}, desc_inval{0}, code_inval{0}, textures_made{0}, samplers_made{0}, upload_kb{0},
        texture_binds{0}, uniform_binds{0}, kickoffs{0}, kickoff_entries{0}, kickoff_max{0}, inflight_waits{0},
        list_splits{0}, early_submits{0};
    std::atomic<uint64_t> gpu_ns{0}, busy_ns{0}, wait_fence_ns{0}, wait_idle_ns{0}, wait_acquire_ns{0}, wait_split_ns{0};
    std::atomic<uint32_t> gpu_lists{0};
} g_stats;
// Busy GPU time of the frames finished last (PollFences), for the renderer's
// dynamic resolution (resot_dk_gpu_busy_us).
uint64_t g_frame_busy_ns = 0;
std::atomic<uint32_t> g_last_frame_busy_us{0}, g_last_frame_seq{0};
// GPU command ring entries appended so far (__wrap_nvGpuChannelAppendEntry).
std::atomic<uint64_t> g_ring_entries{0};

struct TraceEntry { uint64_t tick; const char* op; uint32_t a, b, c, d; };
constexpr uint32_t kTraceSize = 256;
TraceEntry g_trace[kTraceSize];
std::atomic<uint32_t> g_trace_next{0};
inline void Trace(const char* op, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0) {
    uint32_t i = g_trace_next.fetch_add(1, std::memory_order_relaxed) % kTraceSize;
    g_trace[i] = {armGetSystemTick(), op, a, b, c, d};
}
void DumpTrace() {
    uint32_t end = g_trace_next.load();
    uint32_t start = end > kTraceSize ? end - kTraceSize : 0;
    std::fprintf(RESOT_ERR, "[deko3d] last %u GPU commands, oldest first:\n", end - start);
    for (uint32_t i = start; i < end; i++) {
        const TraceEntry& e = g_trace[i % kTraceSize];
        if (!e.op) continue;
        std::fprintf(RESOT_ERR, "[deko3d]   %10llu us %-14s %u %u %u %u\n",
                     (unsigned long long)(armTicksToNs(e.tick) / 1000), e.op, e.a, e.b, e.c, e.d);
    }
}

void DumpHeaps();

// Ends the process from whichever thread found the fault, doing as little as
// possible: on console run 5 the old path (xa2_shutdown freeing buffers the
// audio thread was still using, fflush(stdout) on a worker thread's own
// never-opened stream, then libnx's exit tearing services down under the
// running threads) faulted itself, and that second crash -- not the GPU
// error -- became Atmosphere's crash report and the console's long hang.
extern "C" void resot_log_sync(void);
[[noreturn]] void GpuStalled(const char* where) {
    static std::atomic<int> once{0};
    if (once.fetch_add(1)) for (;;) svcSleepThread(1000000000ll);   // one thread ends the process
    std::fprintf(RESOT_ERR, "[deko3d] GPU stalled or faulted (%s); ending rePOP so the console recovers\n", where);
    DumpTrace();
    DumpHeaps();
    std::fflush(RESOT_ERR);
    resot_log_sync();         // the log ring to the SD card (main_switch.c)
    audoutStopAudioOut();     // only stop the stream; the kernel releases the rest
    svcExitProcess();
}
// The longest single fence wait and where, over the 10 s report ("longest")
// and since the executor's last frame-spike check (resot_dk_frame_wait).
// Diagnostics only: a torn site/length pair is harmless.
uint64_t g_wait_long_ns, g_wait_frame_ns;
const char *g_wait_long_site = "", *g_wait_frame_site = "";
// Every CPU wait for the GPU since start, for the dynamic resolution
// (resot_dk_gpu_wait_us): a CPU that never waits is not held back by the GPU.
std::atomic<uint64_t> g_gpu_wait_total_ns{0};
void WaitFence(DkFence* f, const char* where) {
    uint64_t t0 = armGetSystemTick();
    if (dkFenceWait(f, kGpuStallNs) != DkResult_Success) GpuStalled(where);
    uint64_t ns = armTicksToNs(armGetSystemTick() - t0);
    g_stats.wait_fence_ns += ns;
    if (std::strcmp(where, "frame dump") != 0) g_gpu_wait_total_ns += ns;
    if (ns > g_wait_long_ns) { g_wait_long_ns = ns; g_wait_long_site = where; }
    if (ns > g_wait_frame_ns) { g_wait_frame_ns = ns; g_wait_frame_site = where; }
}

constexpr uint32_t Align(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

constexpr uint32_t kMaxImages = 16384;
constexpr uint32_t kMaxSamplers = 4096;
constexpr uint32_t kSwapImages = 3;
constexpr uint32_t kCmdChunk = 1u << 20;
constexpr uint32_t kUniformChunk = 1u << 20;

DkDevice g_device;
DkQueue g_queue;
std::mutex g_queue_lock;   // queue operations
// heaps, descriptors, retire list, serials. Recursive: a retired object's
// release runs inside MarkDone with this held, and freeing it can retire
// more (a pipeline's last reference to its shader code gives the code back
// through HeapGiveLater -> RetireLater). With a plain mutex that relock was a
// permanent deadlock of the render thread on the console.
std::recursive_mutex g_res_lock;
std::mutex g_uam_lock;     // uam is neither thread-safe nor reentrant
// RE-SoT (run 27 A/B "skin-noopt"): banjo flags for the shaders this thread
// creates next (-1: uam's default, 1471). Set around SDL_CreateGPUShader by
// nv2a_hw_native.inc's ng_vertex_compile; its own disk-cache name.
extern "C" { __thread int g_resot_uam_banjo = -1; }

// ── heaps ──────────────────────────────────────────────────────────────────

struct Alloc {
    DkMemBlock block = nullptr;
    uint32_t offset = 0, size = 0;
    int heap = -1, chunk = -1;
    explicit operator bool() const { return block != nullptr; }
    uint8_t* cpu() const { return static_cast<uint8_t*>(dkMemBlockGetCpuAddr(block)) + offset; }
    DkGpuAddr gpu() const { return dkMemBlockGetGpuAddr(block) + offset; }
};

struct Heap {
    const char* name;
    uint32_t flags, chunk_size, tail;   // tail: bytes left unused at a chunk's end
    struct Chunk { DkMemBlock block; uint32_t size; std::map<uint32_t, uint32_t> free; };
    std::vector<Chunk> chunks;
    uint64_t used = 0;

    Alloc Take(uint32_t size, uint32_t align, int index) {
        size = Align(size, 16);
        for (int c = 0; c < int(chunks.size()); c++) {
            auto& ch = chunks[size_t(c)];
            if (!ch.block) continue;
            for (auto it = ch.free.begin(); it != ch.free.end(); ++it) {
                uint32_t at = Align(it->first, align), end = it->first + it->second;
                if (at + size > end) continue;
                uint32_t lo = it->first;
                ch.free.erase(it);
                if (at > lo) ch.free[lo] = at - lo;
                if (at + size < end) ch.free[at + size] = end - (at + size);
                used += size;
                return Alloc{ch.block, at, size, index, c};
            }
        }
        uint32_t bytes = std::max(chunk_size, Align(size + align + tail, DK_MEMBLOCK_ALIGNMENT));
        DkMemBlockMaker m;
        dkMemBlockMakerDefaults(&m, g_device, bytes);
        m.flags = flags;
        DkMemBlock block = dkMemBlockCreate(&m);
        if (!block) return {};
        Log("%s heap: new %u KB chunk (%llu KB in use)", name, bytes >> 10, (unsigned long long)(used >> 10));
        Chunk ch{block, bytes, {}};
        ch.free[0] = bytes - tail;
        chunks.push_back(std::move(ch));
        return Take(size, align, index);
    }

    void Give(const Alloc& a) {
        auto& f = chunks[size_t(a.chunk)].free;
        uint32_t at = a.offset, size = a.size;
        auto next = f.lower_bound(at);
        if (next != f.end() && at + size == next->first) { size += next->second; next = f.erase(next); }
        if (next != f.begin()) {
            auto prev = std::prev(next);
            if (prev->first + prev->second == at) { prev->second += size; used -= a.size; return; }
        }
        f[at] = size;
        used -= a.size;
    }
};

enum { kHeapImage, kHeapBuffer, kHeapTransfer, kHeapCode, kHeapCount };
Heap g_heaps[kHeapCount] = {
    {"image", DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image, 32u << 20, 0, {}, 0},
    {"buffer", DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, 16u << 20, 0, {}, 0},
    {"transfer", DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached, 16u << 20, 0, {}, 0},
    {"code", DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code, 8u << 20,
     DK_SHADER_CODE_UNUSABLE_SIZE, {}, 0},
};

DkGpuAddr ImageDescriptorsGpu();

// The GPU address ranges of every heap chunk, so a faulting address in the
// GPU's error report names the kind of resource it fell in (or none).
void DumpHeaps() {
    for (int h = 0; h < kHeapCount; h++)
        for (size_t c = 0; c < g_heaps[h].chunks.size(); c++) {
            const auto& ch = g_heaps[h].chunks[c];
            if (!ch.block) continue;
            DkGpuAddr a = dkMemBlockGetGpuAddr(ch.block);
            std::fprintf(RESOT_ERR, "[deko3d] %s chunk %zu: GPU 0x%010llX-0x%010llX\n", g_heaps[h].name, c,
                         (unsigned long long)a, (unsigned long long)(a + ch.size));
        }
    std::fprintf(RESOT_ERR, "[deko3d] descriptors: GPU 0x%010llX\n", (unsigned long long)ImageDescriptorsGpu());
}

Alloc HeapTake(int heap, uint32_t size, uint32_t align) {
    std::lock_guard<std::recursive_mutex> hold(g_res_lock);
    return g_heaps[heap].Take(size, align, heap);
}

// ── serials: one per command buffer, completed in any order ──────────────────

uint64_t g_next_serial = 1;      // the next command buffer's
uint64_t g_completed = 0;        // every serial up to this one is done
std::map<uint64_t, bool> g_open; // serials not yet done (true once finished)
struct Retire { uint64_t serial; std::function<void()> fn; };
std::deque<Retire> g_retire;
std::atomic<uint32_t> g_desc_gen{0}, g_code_gen{0};

void MarkDone(uint64_t serial) {   // g_res_lock held
    auto it = g_open.find(serial);
    if (it != g_open.end()) it->second = true;
    while (!g_open.empty() && g_open.begin()->second) {
        g_completed = g_open.begin()->first;
        g_open.erase(g_open.begin());
    }
    if (g_open.empty()) g_completed = g_next_serial - 1;
    while (!g_retire.empty() && g_retire.front().serial <= g_completed) {
        auto fn = std::move(g_retire.front().fn);
        g_retire.pop_front();
        fn();
    }
}

// Freed once every command buffer opened so far is done: one of them may still
// reference the object (SDL lets the caller release what it has recorded).
void RetireLater(std::function<void()> fn) {
    std::lock_guard<std::recursive_mutex> hold(g_res_lock);
    uint64_t serial = g_next_serial - 1;
    if (serial <= g_completed) fn();
    else g_retire.push_back({serial, std::move(fn)});
}

void HeapGiveLater(const Alloc& a) {
    if (!a) return;
    RetireLater([a] { g_heaps[a.heap].Give(a); });
}

// ── descriptors ────────────────────────────────────────────────────────────

DkMemBlock g_desc_mem;
std::vector<uint32_t> g_free_images, g_free_samplers;
DkImageDescriptor* ImageDescriptors() { return static_cast<DkImageDescriptor*>(dkMemBlockGetCpuAddr(g_desc_mem)); }
DkSamplerDescriptor* SamplerDescriptors() {
    return reinterpret_cast<DkSamplerDescriptor*>(ImageDescriptors() + kMaxImages);
}
DkGpuAddr ImageDescriptorsGpu() { return dkMemBlockGetGpuAddr(g_desc_mem); }
DkGpuAddr SamplerDescriptorsGpu() { return ImageDescriptorsGpu() + kMaxImages * sizeof(DkImageDescriptor); }

int TakeSlot(std::vector<uint32_t>& free) {
    std::lock_guard<std::recursive_mutex> hold(g_res_lock);
    if (free.empty()) return -1;
    uint32_t id = free.back();
    free.pop_back();
    return int(id);
}

// ── formats ────────────────────────────────────────────────────────────────

DkImageFormat ImageFormat(SDL_GPUTextureFormat f) {
    switch (f) {
        case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM: return DkImageFormat_BGRA8_Unorm;
        case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM: return DkImageFormat_RGBA8_Unorm;
        case SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT: return DkImageFormat_Z24S8;
        case SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT: return DkImageFormat_ZF32_X24S8;
        case SDL_GPU_TEXTUREFORMAT_D16_UNORM: return DkImageFormat_Z16;
        case SDL_GPU_TEXTUREFORMAT_D32_FLOAT: return DkImageFormat_ZF32;
        case SDL_GPU_TEXTUREFORMAT_R8_UNORM: return DkImageFormat_R8_Unorm;
        case SDL_GPU_TEXTUREFORMAT_R32_FLOAT: return DkImageFormat_R32_Float;
        case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT: return DkImageFormat_RGBA16_Float;
        // RE-SoT (run 37): the guest's DXT1/3/5 textures kept compressed
        case SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM: return DkImageFormat_RGBA_BC1;
        case SDL_GPU_TEXTUREFORMAT_BC2_RGBA_UNORM: return DkImageFormat_RGBA_BC2;
        case SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM: return DkImageFormat_RGBA_BC3;
        default: return DkImageFormat_None;
    }
}
bool IsDepth(SDL_GPUTextureFormat f) {
    return f == SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT || f == SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT ||
           f == SDL_GPU_TEXTUREFORMAT_D16_UNORM || f == SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
}
bool HasStencil(SDL_GPUTextureFormat f) {
    return f == SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT || f == SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT;
}
// Bytes per 4x4 block of a block-compressed format, 0 otherwise.
uint32_t BlockBytes(SDL_GPUTextureFormat f) {
    switch (f) {
        case SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM: return 8;
        case SDL_GPU_TEXTUREFORMAT_BC2_RGBA_UNORM: case SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM: return 16;
        default: return 0;
    }
}
uint32_t BytesPerPixel(SDL_GPUTextureFormat f) {
    switch (f) {
        case SDL_GPU_TEXTUREFORMAT_R8_UNORM: return 1;
        case SDL_GPU_TEXTUREFORMAT_D16_UNORM: return 2;
        case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT: case SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT: return 8;
        default: return 4;
    }
}
DkCompareOp Compare(SDL_GPUCompareOp op) {
    switch (op) {
        case SDL_GPU_COMPAREOP_NEVER: return DkCompareOp_Never;
        case SDL_GPU_COMPAREOP_LESS: return DkCompareOp_Less;
        case SDL_GPU_COMPAREOP_EQUAL: return DkCompareOp_Equal;
        case SDL_GPU_COMPAREOP_LESS_OR_EQUAL: return DkCompareOp_Lequal;
        case SDL_GPU_COMPAREOP_GREATER: return DkCompareOp_Greater;
        case SDL_GPU_COMPAREOP_NOT_EQUAL: return DkCompareOp_NotEqual;
        case SDL_GPU_COMPAREOP_GREATER_OR_EQUAL: return DkCompareOp_Gequal;
        default: return DkCompareOp_Always;
    }
}
DkStencilOp Stencil(SDL_GPUStencilOp op) {
    switch (op) {
        case SDL_GPU_STENCILOP_ZERO: return DkStencilOp_Zero;
        case SDL_GPU_STENCILOP_REPLACE: return DkStencilOp_Replace;
        case SDL_GPU_STENCILOP_INCREMENT_AND_CLAMP: return DkStencilOp_Incr;
        case SDL_GPU_STENCILOP_DECREMENT_AND_CLAMP: return DkStencilOp_Decr;
        case SDL_GPU_STENCILOP_INVERT: return DkStencilOp_Invert;
        case SDL_GPU_STENCILOP_INCREMENT_AND_WRAP: return DkStencilOp_IncrWrap;
        case SDL_GPU_STENCILOP_DECREMENT_AND_WRAP: return DkStencilOp_DecrWrap;
        default: return DkStencilOp_Keep;
    }
}
DkBlendFactor Factor(SDL_GPUBlendFactor f) {
    switch (f) {
        case SDL_GPU_BLENDFACTOR_ZERO: return DkBlendFactor_Zero;
        case SDL_GPU_BLENDFACTOR_ONE: return DkBlendFactor_One;
        case SDL_GPU_BLENDFACTOR_SRC_COLOR: return DkBlendFactor_SrcColor;
        case SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR: return DkBlendFactor_InvSrcColor;
        case SDL_GPU_BLENDFACTOR_DST_COLOR: return DkBlendFactor_DstColor;
        case SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR: return DkBlendFactor_InvDstColor;
        case SDL_GPU_BLENDFACTOR_SRC_ALPHA: return DkBlendFactor_SrcAlpha;
        case SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA: return DkBlendFactor_InvSrcAlpha;
        case SDL_GPU_BLENDFACTOR_DST_ALPHA: return DkBlendFactor_DstAlpha;
        case SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA: return DkBlendFactor_InvDstAlpha;
        case SDL_GPU_BLENDFACTOR_CONSTANT_COLOR: return DkBlendFactor_ConstColor;
        case SDL_GPU_BLENDFACTOR_ONE_MINUS_CONSTANT_COLOR: return DkBlendFactor_InvConstColor;
        case SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE: return DkBlendFactor_SrcAlphaSaturate;
        default: return DkBlendFactor_One;
    }
}
DkBlendOp BlendOp(SDL_GPUBlendOp op) {
    switch (op) {
        case SDL_GPU_BLENDOP_SUBTRACT: return DkBlendOp_Sub;
        case SDL_GPU_BLENDOP_REVERSE_SUBTRACT: return DkBlendOp_RevSub;
        case SDL_GPU_BLENDOP_MIN: return DkBlendOp_Min;
        case SDL_GPU_BLENDOP_MAX: return DkBlendOp_Max;
        default: return DkBlendOp_Add;
    }
}
DkWrapMode Wrap(SDL_GPUSamplerAddressMode m) {
    switch (m) {
        case SDL_GPU_SAMPLERADDRESSMODE_MIRRORED_REPEAT: return DkWrapMode_MirroredRepeat;
        case SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE: return DkWrapMode_ClampToEdge;
        default: return DkWrapMode_Repeat;
    }
}
// RE-SoT (run 32): 0x10000 | DkVtxAttribSize | DkVtxAttribType << 8 | isBgra << 11:
// a deko3d vertex format given straight through, for the native renderer's raw
// guest vertex layouts (nv2a_hw_native.inc, ng_raw_layout): D3DCOLOR (BGRA
// bytes), 16-bit normalized/scaled shorts and 8-bit bytes the GPU converts
// itself, so the executor no longer converts those vertices one by one.
bool VertexFormat(SDL_GPUVertexElementFormat f, DkVtxAttribSize& size, DkVtxAttribType& type, bool* bgra = nullptr) {
    if (bgra) *bgra = false;
    if (uint32_t(f) & 0x10000u) {
        size = DkVtxAttribSize(uint32_t(f) & 0xFFu);
        type = DkVtxAttribType((uint32_t(f) >> 8) & 7u);
        if (bgra) *bgra = (uint32_t(f) >> 11) & 1u;
        return true;
    }
    switch (f) {
        case SDL_GPU_VERTEXELEMENTFORMAT_FLOAT: size = DkVtxAttribSize_1x32; type = DkVtxAttribType_Float; return true;
        case SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2: size = DkVtxAttribSize_2x32; type = DkVtxAttribType_Float; return true;
        case SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3: size = DkVtxAttribSize_3x32; type = DkVtxAttribType_Float; return true;
        case SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4: size = DkVtxAttribSize_4x32; type = DkVtxAttribType_Float; return true;
        case SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM: size = DkVtxAttribSize_4x8; type = DkVtxAttribType_Unorm; return true;
        case SDL_GPU_VERTEXELEMENTFORMAT_UINT: size = DkVtxAttribSize_1x32; type = DkVtxAttribType_Uint; return true;
        default: return false;
    }
}
DkPrimitive Primitive(SDL_GPUPrimitiveType p) {
    switch (p) {
        case SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP: return DkPrimitive_TriangleStrip;
        case SDL_GPU_PRIMITIVETYPE_LINELIST: return DkPrimitive_Lines;
        case SDL_GPU_PRIMITIVETYPE_LINESTRIP: return DkPrimitive_LineStrip;
        case SDL_GPU_PRIMITIVETYPE_POINTLIST: return DkPrimitive_Points;
        default: return DkPrimitive_Triangles;
    }
}

}  // namespace

// ── the SDL objects ─────────────────────────────────────────────────────────

struct SDL_GPUDevice {
    SDL_PropertiesID props = 0;
};

struct SDL_GPUTexture {
    DkImageLayout layout;
    DkImage image;
    Alloc mem;
    SDL_GPUTextureFormat format;
    DkImageFormat dk_format;
    uint32_t w, h, layers, levels;
    bool cube, swapchain;
    int desc = -1;
    // Barrier epochs (PassHazards): the epoch in which a render pass last
    // wrote this texture, and in which a draw last sampled it.
    uint64_t w_epoch = 0, s_epoch = 0;
};

// Render targets made since the last pass started, cleared before first use
// (ClearNewTargets): on the console a new image holds whatever its memory held
// before -- Ryujinx hands out zeroed memory -- and the menus sampled unwritten
// parts of new targets as black specks.
std::vector<SDL_GPUTexture*> g_new_targets;

struct SDL_GPUSampler { int desc = -1; uint8_t aniso = 1, lin = 0; };   // aniso/lin: GPU-SLOW reports

struct SDL_GPUBuffer { Alloc mem; uint32_t size; };

struct SDL_GPUTransferBuffer {
    uint32_t size;
    bool download;
    struct Backing { Alloc mem; uint64_t last_use = 0; };
    // A deque: command buffers keep pointers to backings (Submit stamps
    // last_use through them), and push_back on a vector moved the elements,
    // leaving those pointers into freed memory: a write into the heap that
    // surfaced later as a free() fault in glslang.
    std::deque<Backing> backings;
    size_t current = 0;
};

struct ShaderCode { Alloc mem; ~ShaderCode() { HeapGiveLater(mem); } };

struct SDL_GPUShader {
    DkShader shader;
    std::shared_ptr<ShaderCode> code;
    SDL_GPUShaderStage stage;
    uint32_t cube_slots = 0, flat_slots = 0;   // texture slots sampled as cube / 2D
    uint32_t code_sz = 0, gprs = 0;            // GPU-SLOW reports
};

struct SDL_GPUGraphicsPipeline {
    DkShader vs, fs;
    uint32_t fs_cube_slots = 0, fs_flat_slots = 0;
    uint32_t fs_sz = 0, fs_gprs = 0;   // GPU-SLOW reports
    std::shared_ptr<ShaderCode> vs_code, fs_code;
    DkRasterizerState rs;
    DkColorState cs;
    DkColorWriteState cws;
    DkBlendState bs;
    DkDepthStencilState ds;
    DkVtxAttribState attribs[DK_MAX_VERTEX_ATTRIBS];
    uint32_t num_attribs;
    DkVtxBufferState buffers[DK_MAX_VERTEX_BUFFERS];
    uint32_t num_buffers;
    DkPrimitive prim;
    uint8_t stencil_compare_mask, stencil_write_mask;
    bool depth_bias;
    float bias_constant, bias_clamp, bias_slope;
};

struct SDL_GPUFence { DkFence fence; uint64_t serial; };

struct NxQuery { Alloc mem; uint64_t serial = 0; bool pending = false; };

struct SDL_GPURenderPass { SDL_GPUCommandBuffer* cmd; };
struct SDL_GPUCopyPass { SDL_GPUCommandBuffer* cmd; };

struct SDL_GPUCommandBuffer {
    DkCmdBuf cb = nullptr;
    std::vector<DkMemBlock> chunks;
    size_t next_chunk = 0;
    std::vector<DkMemBlock> uniform_chunks;
    size_t uniform_chunk = 0;
    uint32_t uniform_used = 0;
    uint64_t serial = 0;
    bool open = false, in_flight = false;
    DkFence fence;
    int present_slot = -1;
    SDL_GPUGraphicsPipeline* pipeline = nullptr;
    uint8_t stencil_ref = 0;
    uint32_t desc_gen = ~0u, code_gen = ~0u;
    uint32_t target_w = 0, target_h = 0;
    // Validation state: what the bound index buffer can hold, and which
    // fragment texture slots hold a cube map (bit set) or anything (known).
    uint64_t ib_avail = 0;
    uint32_t ib_isize = 2;
    uint32_t tex_known = 0, tex_cube = 0;
    // Fragment texture handles: what the renderer asked for (want) and what
    // this command buffer last bound (gpu). Bound at draw time, in one call.
    DkResHandle tex_want[32] = {}, tex_gpu[32] = {};
    uint32_t tex_gpu_valid = 0;
    // GPU command entries this list has started since it was last handed to
    // the GPU (an estimate: each barrier, texture, uniform and shader bind
    // ends one), and the fence of the piece handed over last (SplitList).
    uint32_t splits = 0;
    // Pieces handed to the GPU by SplitList and not known finished, oldest
    // first, each with the ring-entry count (g_ring_entries) before it.
    static constexpr int kMaxPieces = 6;
    DkFence piece_fence[kMaxPieces];
    uint64_t piece_start[kMaxPieces];
    int pieces = 0;
    uint64_t ring_first = ~0ull;   // g_ring_entries when its first piece went to the GPU
    // The uniform buffers bound last, per stage (0 vertex, 1 fragment) and
    // slot, so a split can bind them again.
    DkGpuAddr ubo_addr[2][DK_NUM_UNIFORM_BUFS] = {};
    uint32_t ubo_size[2][DK_NUM_UNIFORM_BUFS] = {};
    uint32_t ubo_valid[2] = {};
    // Dynamic state set inside the current render pass, for the same reason.
    DkViewport viewport = {};
    DkScissor scissor = {};
    float blend[4] = {};
    bool viewport_set = false, scissor_set = false, blend_set = false;
    std::vector<NxQuery*> queries;
    std::vector<SDL_GPUTransferBuffer::Backing*> transfers;
    // Upload staging: each upload's bytes are copied here when it is recorded
    // (see Stage), so a transfer buffer is free again at once.
    std::vector<Alloc> staging;
    Alloc gpu_time;   // two timestamp reports: when the GPU starts and ends this buffer
    // A timestamp at every render pass start (up to kPassTimes), so a frame
    // that takes the GPU over 100 ms can name its slowest passes ([GPU-SLOW]).
    static constexpr uint32_t kPassTimes = 128;
    Alloc pass_time;
    uint32_t pass_n = 0, pass_w[kPassTimes], pass_h[kPassTimes];
    int pass_open = -1;   // the pass whose end timestamp SDL_EndGPURenderPass writes
    uint32_t pass_draws0[kPassTimes], pass_idx0[kPassTimes];
    // GPU-SLOW reports: per pass, the largest fragment program bound and the
    // largest texture sampled (with its sampler's anisotropy and filtering).
    uint32_t pass_fs[kPassTimes], pass_fsg[kPassTimes], pass_tex[kPassTimes][4], pass_an[kPassTimes];
    uint32_t draw_count = 0, index_count = 0;
    size_t staging_chunk = 0;
    uint32_t staging_used = 0;
    uint64_t staging_total = 0;
    SDL_GPURenderPass render_pass{this};
    SDL_GPUCopyPass copy_pass{this};
};

namespace {

std::vector<SDL_GPUCommandBuffer*> g_cmds;
// RESOT_FRAME_DUMP (Submit): when the device was made, and the seconds asked for.
uint64_t g_dump_start;
std::vector<unsigned> g_dump_secs;
size_t g_dump_next;
unsigned g_dump_burst_index;   // RESOT_FRAME_DUMP_BURST: which frame of the burst, 0 = none
unsigned g_dump_user_id, g_dump_user_k;   // Minus + L captures: which one, which frame
extern "C" volatile int g_resot_dump_request;
int g_dummy_image = -1, g_dummy_sampler = -1, g_dummy_cube = -1;

// ── swapchain ──────────────────────────────────────────────────────────────

DkSwapchain g_swapchain;
SDL_GPUTexture g_swap_tex[kSwapImages];
Alloc g_swap_mem;
SDL_Window* g_window;
unsigned g_window_epoch;
uint32_t g_swap_interval = 1;

void QueueIdle(const char* where) {
    DkFence f;
    {
        std::lock_guard<std::mutex> hold(g_queue_lock);
        dkQueueSignalFence(g_queue, &f, true);
        dkQueueFlush(g_queue);
    }
    WaitFence(&f, where);
}

void DestroySwapchain() {
    if (!g_swapchain) return;
    QueueIdle("swapchain teardown");
    dkSwapchainDestroy(g_swapchain);
    g_swapchain = nullptr;
    for (auto& t : g_swap_tex)
        if (t.desc >= 0) { std::lock_guard<std::recursive_mutex> hold(g_res_lock); g_free_images.push_back(uint32_t(t.desc)); t.desc = -1; }
    std::lock_guard<std::recursive_mutex> hold(g_res_lock);
    if (g_swap_mem) g_heaps[kHeapImage].Give(g_swap_mem);
    g_swap_mem = {};
}

bool CreateSwapchain(SDL_Window* window) {
    int w = 1280, h = 720;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    g_window_epoch = resot_nx_window_epoch(window);
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, g_device);
    // No hardware compression: the renderer blits into these images with the
    // 2D engine and frame dumps read them with the copy engine, neither of
    // which keeps a compressed image consistent (Ryujinx ignores compression,
    // the console does not).
    lm.flags = DkImageFlags_UsageRender | DkImageFlags_UsagePresent |
               DkImageFlags_Usage2DEngine;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.dimensions[0] = uint32_t(w);
    lm.dimensions[1] = uint32_t(h);
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &lm);
    uint32_t align = dkImageLayoutGetAlignment(&layout);
    uint32_t bytes = Align(uint32_t(dkImageLayoutGetSize(&layout)), align);
    g_swap_mem = HeapTake(kHeapImage, bytes * kSwapImages, align);
    if (!g_swap_mem) return false;
    const DkImage* images[kSwapImages];
    for (uint32_t i = 0; i < kSwapImages; i++) {
        SDL_GPUTexture& t = g_swap_tex[i];
        t.layout = layout;
        dkImageInitialize(&t.image, &layout, g_swap_mem.block, g_swap_mem.offset + i * bytes);
        t.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        t.dk_format = DkImageFormat_RGBA8_Unorm;
        t.w = uint32_t(w); t.h = uint32_t(h); t.layers = 1; t.levels = 1;
        t.cube = false; t.swapchain = true;
        t.desc = -1;
        images[i] = &t.image;
    }
    nwindowSetDimensions(nwindowGetDefault(), uint32_t(w), uint32_t(h));
    DkSwapchainMaker sm;
    dkSwapchainMakerDefaults(&sm, g_device, nwindowGetDefault(), images, kSwapImages);
    g_swapchain = dkSwapchainCreate(&sm);
    if (!g_swapchain) return false;
    dkSwapchainSetSwapInterval(g_swapchain, g_swap_interval);
    Log("swapchain: %u RGBA8 images of %dx%d, swap interval %u", kSwapImages, w, h, g_swap_interval);
    return true;
}

// ── command buffers ────────────────────────────────────────────────────────

void AddCmdMemory(void* user, DkCmdBuf cb, size_t min_size) {
    auto* cmd = static_cast<SDL_GPUCommandBuffer*>(user);
    uint32_t size = std::max<uint32_t>(kCmdChunk, Align(uint32_t(min_size), DK_MEMBLOCK_ALIGNMENT));
    if (cmd->next_chunk >= cmd->chunks.size() || dkMemBlockGetSize(cmd->chunks[cmd->next_chunk]) < size) {
        DkMemBlockMaker m;
        dkMemBlockMakerDefaults(&m, g_device, size);
        m.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        DkMemBlock b = dkMemBlockCreate(&m);
        if (cmd->next_chunk >= cmd->chunks.size()) cmd->chunks.push_back(b);
        else cmd->chunks.insert(cmd->chunks.begin() + long(cmd->next_chunk), b);
    }
    DkMemBlock b = cmd->chunks[cmd->next_chunk++];
    dkCmdBufAddMemory(cb, b, 0, dkMemBlockGetSize(b));
}

void PollFences() {
    std::lock_guard<std::recursive_mutex> hold(g_res_lock);
    for (auto* c : g_cmds)
        if (c->in_flight && dkFenceWait(&c->fence, 0) == DkResult_Success) {
            c->in_flight = false;
            if (c->gpu_time) {   // DkCounter_Timestamp reports: {value, timestamp in ns}
                const volatile uint64_t* r = reinterpret_cast<const volatile uint64_t*>(c->gpu_time.cpu());
                // The reports' timestamps are GPU ticks, not ns (deko3d.h:
                // dkTimestampToNs = ticks * 625 / 384). Until run 39 they were
                // read as ns, so every GPU time logged was 1.63x too small:
                // run 38's "14.6 ms" heavy frames were 23.8 ms, the GPU the
                // limit, and the dynamic resolution's 14 ms budget really 23.
                uint64_t start = dkTimestampToNs(r[1]), end = dkTimestampToNs(r[3]);
                if (end > start && end - start < 5000000000ull) { g_stats.gpu_ns += end - start; g_stats.gpu_lists++; }
                // Busy time: the sum of the passes' own durations (start to
                // end stamp), what the dynamic resolution steers by.
                uint64_t busy = 0;
                if (c->pass_time) {
                    const volatile uint64_t* bt = reinterpret_cast<const volatile uint64_t*>(c->pass_time.cpu());
                    for (uint32_t i = 0; i < c->pass_n; i++) {
                        uint64_t t0 = dkTimestampToNs(bt[i * 4 + 1]), t1 = dkTimestampToNs(bt[i * 4 + 3]);
                        if (t1 > t0 && t1 - t0 < 1000000000ull) busy += t1 - t0;
                    }
                }
                g_stats.busy_ns += busy;
                g_frame_busy_ns += busy;
                if (c->present_slot >= 0) {
                    g_last_frame_busy_us.store(uint32_t(std::min<uint64_t>(g_frame_busy_ns / 1000, 1000000)));
                    g_last_frame_seq.fetch_add(1);
                    g_frame_busy_ns = 0;
                }
                static int slow_told, profile_told;
                static uint32_t profile_tick;
                // GPU-PROFILE (run 28): every ~300 frames, one frame over 12 ms of GPU
                // time is broken down the same way, for the locked-60 work.
                bool slow = end > start && end - start > 100000000ull && end - start < 5000000000ull && slow_told < 60;
                bool profile = !slow && busy > 16000000ull && busy < 100000000ull &&
                               ++profile_tick >= 300 && profile_told < 200;
                if ((slow || profile) && c->pass_time && c->pass_n) {
                    if (profile) profile_tick = 0;
                    const volatile uint64_t* pt = reinterpret_cast<const volatile uint64_t*>(c->pass_time.cpu());
                    constexpr int kTop = 6;
                    struct P { double ms; uint32_t i; } top[kTop] = {};
                    double full_ms = 0, small_ms = 0, pre_ms = dkTimestampToNs(pt[1]) > start ? (dkTimestampToNs(pt[1]) - start) / 1e6 : 0.0;
                    for (uint32_t i = 0; i < c->pass_n; i++) {
                        uint64_t t0 = dkTimestampToNs(pt[i * 4 + 1]), t1 = dkTimestampToNs(pt[i * 4 + 3]);   // the pass's own start and end
                        double ms = t1 > t0 && t1 - t0 < 1000000000ull ? (t1 - t0) / 1e6 : 0.0;
                        (c->pass_w[i] >= 640 ? full_ms : small_ms) += ms;
                        for (int k = 0; k < kTop; k++)
                            if (ms > top[k].ms) { for (int j = kTop - 1; j > k; j--) top[j] = top[j - 1]; top[k] = {ms, i}; break; }
                    }
                    char line[1536]; int at = 0;
                    at += std::snprintf(line, sizeof line, " %u passes busy %.1f ms: %.1f ms in full-size targets, %.1f in smaller, %.1f before the first;",
                                        c->pass_n, busy / 1e6, full_ms, small_ms, pre_ms);
                    for (int k = 0; k < kTop && top[k].ms > 0; k++) {
                        uint32_t i = top[k].i;
                        uint32_t d1 = i + 1 < c->pass_n ? c->pass_draws0[i + 1] : c->draw_count;
                        uint32_t x1 = i + 1 < c->pass_n ? c->pass_idx0[i + 1] : c->index_count;
                        at += std::snprintf(line + at, sizeof line - at,
                                            " pass %u/%u %ux%u %u draws %u indices %.1f ms (fs %uB %ur, tex %ux%u L%u f%u, an%u%s);",
                                            i, c->pass_n, c->pass_w[i], c->pass_h[i], d1 - c->pass_draws0[i],
                                            x1 - c->pass_idx0[i], top[k].ms, c->pass_fs[i], c->pass_fsg[i],
                                            c->pass_tex[i][0], c->pass_tex[i][1], c->pass_tex[i][2], c->pass_tex[i][3],
                                            c->pass_an[i] >> 1, (c->pass_an[i] & 1) ? " lin" : "");
                    }
                    if (slow) {
                        slow_told++;
                        Log("GPU-SLOW frame %.0f ms span, %u draws:%s", (end - start) / 1e6, c->draw_count, line);
                    } else {
                        profile_told++;
                        Log("GPU-PROFILE frame %.1f ms span, %u draws:%s", (end - start) / 1e6, c->draw_count, line);
                    }
                }
            }
            for (auto* q : c->queries) q->pending = false;
            c->queries.clear();
            MarkDone(c->serial);
        }
}

// Every fragment or full barrier starts a new epoch: work recorded before it
// is finished, and its render targets are visible to texture reads after it.
uint64_t g_barrier_epoch = 1;
void CountBarrier(DkBarrier barrier, uint32_t flags) {
    if (barrier == DkBarrier_Full || barrier == DkBarrier_Fragments) g_barrier_epoch++;
    if (barrier == DkBarrier_Full) g_stats.full_barriers++;
    else if (barrier == DkBarrier_Fragments) g_stats.frag_barriers++;
    if (flags & DkInvalidateFlags_L2Cache) g_stats.l2_flushes++;
}

void GpuBarrier(SDL_GPUCommandBuffer* c, DkBarrier barrier, uint32_t flags) {
    CountBarrier(barrier, flags);
    c->splits++;
    dkCmdBufBarrier(c->cb, barrier, flags);
}

void Hazards(SDL_GPUCommandBuffer* c, DkBarrier barrier, uint32_t flags) {
    uint32_t d = g_desc_gen.load(), s = g_code_gen.load();
    if (d != c->desc_gen) {
        barrier = DkBarrier_Full; flags |= DkInvalidateFlags_Descriptors; c->desc_gen = d; g_stats.desc_inval++;
    }
    if (s != c->code_gen) { flags |= DkInvalidateFlags_Shader; c->code_gen = s; g_stats.code_inval++; }
    if (barrier != DkBarrier_None || flags) { CountBarrier(barrier, flags); c->splits++; dkCmdBufBarrier(c->cb, barrier, flags); }
}

Alloc UniformSpace(SDL_GPUCommandBuffer* c, uint32_t bytes) {
    bytes = Align(bytes, DK_UNIFORM_BUF_ALIGNMENT);
    if (c->uniform_chunk >= c->uniform_chunks.size() || c->uniform_used + bytes > kUniformChunk) {
        if (c->uniform_chunk < c->uniform_chunks.size() && c->uniform_used) c->uniform_chunk++;
        c->uniform_used = 0;
        if (c->uniform_chunk >= c->uniform_chunks.size()) {
            DkMemBlockMaker m;
            dkMemBlockMakerDefaults(&m, g_device, kUniformChunk);
            m.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
            c->uniform_chunks.push_back(dkMemBlockCreate(&m));
        }
    }
    Alloc a{c->uniform_chunks[c->uniform_chunk], c->uniform_used, bytes, -1, -1};
    c->uniform_used += bytes;
    return a;
}

void View(const SDL_GPUTexture* t, DkImageView& v, uint32_t level, uint32_t layer, bool single) {
    dkImageViewDefaults(&v, &t->image);
    if (single) {
        if (t->cube) v.type = DkImageType_2D;
        v.layerOffset = uint16_t(layer);
        v.layerCount = 1;
        v.mipLevelOffset = uint8_t(level);
        v.mipLevelCount = 1;
    }
}

// ── shaders: SPIR-V -> GLSL -> DKSH ────────────────────────────────────────

struct DkshHeader { uint32_t magic, header_sz, control_sz, code_sz, programs_off, num_programs; };

std::string ToGlsl(const uint32_t* words, size_t count, bool vertex, std::string& error,
                   uint32_t* cube_slots = nullptr, uint32_t* flat_slots = nullptr) {
    try {
        spirv_cross::CompilerGLSL glsl(words, count);
        spirv_cross::CompilerGLSL::Options opt;
        opt.version = 460;
        opt.es = false;
        opt.vulkan_semantics = false;          // uam's front end is desktop GLSL
        opt.separate_shader_objects = true;    // each stage on its own
        opt.enable_420pack_extension = false;
        glsl.set_common_options(opt);
        // SDL's layout: textures and samplers in set 0 (vertex) or 2
        // (fragment), binding = slot; uniform buffers in set 1 or 3. deko3d's
        // slots are per stage, so the binding is the slot and the set goes.
        glsl.build_combined_image_samplers();
        for (const auto& c : glsl.get_combined_image_samplers()) {
            uint32_t binding = glsl.get_decoration(c.image_id, spv::DecorationBinding);
            glsl.set_decoration(c.combined_id, spv::DecorationBinding, binding);
            glsl.set_name(c.combined_id, "tex" + std::to_string(binding));
            if (binding < 32) {
                bool cube = glsl.get_type_from_variable(c.image_id).image.dim == spv::DimCube;
                if (cube && cube_slots) *cube_slots |= 1u << binding;
                if (!cube && flat_slots) *flat_slots |= 1u << binding;
            }
        }
        spirv_cross::ShaderResources res = glsl.get_shader_resources();
        for (const auto& r : res.uniform_buffers) glsl.unset_decoration(r.id, spv::DecorationDescriptorSet);
        for (const auto& r : res.sampled_images) glsl.unset_decoration(r.id, spv::DecorationDescriptorSet);
        (void)vertex;
        return glsl.compile();
    } catch (const std::exception& e) {
        error = e.what();
        return {};
    }
}

uint64_t Hash(const void* data, size_t bytes, uint64_t h = 14695981039346656037ull) {
    const auto* p = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < bytes; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

std::vector<uint8_t> Dksh(const std::string& glsl, bool vertex, bool keep_file = true) {
    char path[128];
    const int banjo = g_resot_uam_banjo;
    if (banjo >= 0)
        std::snprintf(path, sizeof path, "shadercache/dk1-%c-%016llx-b%d.dksh", vertex ? 'v' : 'f',
                      (unsigned long long)Hash(glsl.data(), glsl.size()), banjo);
    else
        std::snprintf(path, sizeof path, "shadercache/dk1-%c-%016llx.dksh", vertex ? 'v' : 'f',
                      (unsigned long long)Hash(glsl.data(), glsl.size()));
    std::vector<uint8_t> out;
    if (FILE* f = std::fopen(path, "rb")) {
        std::fseek(f, 0, SEEK_END);
        long n = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (n > long(sizeof(DkshHeader))) {
            out.resize(size_t(n));
            if (std::fread(out.data(), 1, out.size(), f) != out.size()) out.clear();
        }
        std::fclose(f);
        if (!out.empty()) return out;
    }
    {
        std::lock_guard<std::mutex> hold(g_uam_lock);
        static bool init = (uam::init(true), true);
        (void)init;
        if (banjo >= 0) uam::setBanjoFlags(unsigned(banjo));
        uam::Result r = uam::compile(vertex ? uam::Stage::Vertex : uam::Stage::Fragment, glsl.c_str());
        if (banjo >= 0) uam::setBanjoFlags(1471);   // uam's default (nv50_ir_peephole.cpp)
        if (!r.ok) {
            Log("uam failed (%s shader): %s", vertex ? "vertex" : "fragment", r.log.c_str());
            return {};
        }
        out = std::move(r.dksh);
    }
    // RE-SoT (2026-12-23, from reWW): a prepared program goes into shaders.pack instead of a file of its own.
    if (FILE* f = keep_file ? std::fopen(path, "wb") : nullptr) {
        std::fwrite(out.data(), 1, out.size(), f);
        std::fclose(f);
    }
    return out;
}

bool LoadShader(const std::vector<uint8_t>& dksh, DkShader& shader, std::shared_ptr<ShaderCode>& code) {
    DkshHeader h;
    if (dksh.size() < sizeof h) return false;
    std::memcpy(&h, dksh.data(), sizeof h);
    if (h.control_sz + h.code_sz > dksh.size() || !h.code_sz) return false;
    code = std::make_shared<ShaderCode>();
    code->mem = HeapTake(kHeapCode, h.code_sz, DK_SHADER_CODE_ALIGNMENT);
    if (!code->mem) return false;
    std::memcpy(code->mem.cpu(), dksh.data() + h.control_sz, h.code_sz);
    DkShaderMaker m;
    dkShaderMakerDefaults(&m, code->mem.block, code->mem.offset);
    m.control = dksh.data();
    m.programId = 0;
    dkShaderInitialize(&shader, &m);
    g_code_gen++;
    return dkShaderIsValid(&shader);
}

// ── occlusion queries (resot_gpu_query.h) ──────────────────────────────────

void* SDLCALL QueryCreate(SDL_GPUDevice*) {
    auto* q = new NxQuery;
    q->mem = HeapTake(kHeapBuffer, 32, 16);
    if (!q->mem) { delete q; return nullptr; }
    std::memset(q->mem.cpu(), 0, 32);
    return q;
}
void SDLCALL QueryDestroy(SDL_GPUDevice*, void* query) {
    auto* q = static_cast<NxQuery*>(query);
    if (!q) return;
    Alloc a = q->mem;
    RetireLater([a, q] { g_heaps[kHeapBuffer].Give(a); delete q; });
}
void SDLCALL QueryReset(SDL_GPUCommandBuffer*, void*) {}
void SDLCALL QueryBegin(SDL_GPUCommandBuffer* cmd, void* query) {
    auto* q = static_cast<NxQuery*>(query);
    dkCmdBufReportCounter(cmd->cb, DkCounter_SamplesPassed, q->mem.gpu());
}
void SDLCALL QueryEnd(SDL_GPUCommandBuffer* cmd, void* query) {
    auto* q = static_cast<NxQuery*>(query);
    dkCmdBufReportCounter(cmd->cb, DkCounter_SamplesPassed, q->mem.gpu() + 16);
    q->pending = true;
    q->serial = cmd->serial;
    cmd->queries.push_back(q);
}
void SDLCALL QueryResolve(SDL_GPUCommandBuffer*, void*) {}
bool SDLCALL QueryRead(SDL_GPUDevice*, void* query, Uint64* samples) {
    auto* q = static_cast<NxQuery*>(query);
    PollFences();
    if (q->pending) return false;
    uint64_t begin, end;
    std::memcpy(&begin, q->mem.cpu(), 8);
    std::memcpy(&end, q->mem.cpu() + 16, 8);
    *samples = end >= begin ? end - begin : 0;
    return true;
}
bool SDLCALL QueryHealthy(SDL_GPUDevice*) { return !dkQueueIsInErrorState(g_queue); }

const ResotGpuQueryAPI g_query_api = {
    RESOT_GPU_QUERY_ABI, sizeof(ResotGpuQueryAPI), "vulkan",
    QueryCreate, QueryDestroy, QueryReset, QueryBegin, QueryEnd, QueryResolve, QueryRead, QueryHealthy,
};

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// SDL3 entry points
// ═══════════════════════════════════════════════════════════════════════════

extern "C" {

// The longest fence wait since the last call, in ms, and where it was: the
// executor's frame-spike line (nv2a_hw_native.inc).
// The GPU's busy time in the passes of the last finished frame, in µs, and a
// count that advances with each finished frame.
// All CPU waits for the GPU so far, in µs (monotonic; WaitFence).
uint64_t resot_dk_gpu_wait_us(void) {
    return g_gpu_wait_total_ns.load() / 1000;
}

uint32_t resot_dk_gpu_busy_us(uint32_t* seq) {
    *seq = g_last_frame_seq.load();
    return g_last_frame_busy_us.load();
}

double resot_dk_frame_wait(const char** where) {
    double ms = g_wait_frame_ns / 1e6;
    *where = g_wait_frame_site;
    g_wait_frame_ns = 0;
    g_wait_frame_site = "";
    return ms;
}

// Before the process ends (main_switch.c): the GPU finishes what it was
// given, at most kGpuStallNs, so no channel is torn down mid-work.
void resot_nx_gpu_quiesce(void) {
    if (!g_queue) return;
    DkFence f;
    {
        std::lock_guard<std::mutex> hold(g_queue_lock);
        dkQueueSignalFence(g_queue, &f, true);
        dkQueueFlush(g_queue);
    }
    dkFenceWait(&f, kGpuStallNs);
}

const ResotGpuQueryAPI* SDLCALL RESOT_GetVulkanQueryAPI(Uint32 version) {
    return version == RESOT_GPU_QUERY_ABI ? &g_query_api : nullptr;
}
void SDLCALL RESOT_SetVulkanPipelineCachePath(const char*) {}   // DKSH files are the cache
bool SDLCALL RESOT_SaveVulkanPipelineCache(SDL_GPUDevice*) { return true; }

SDL_GPUDevice* SDL_CreateGPUDeviceWithProperties(SDL_PropertiesID) {
    static SDL_GPUDevice device;
    if (g_device) return &device;
    DkDeviceMaker dm;
    dkDeviceMakerDefaults(&dm);   // depth 0..1, upper-left origin: Direct3D's conventions
    g_device = dkDeviceCreate(&dm);
    if (!g_device) { SDL_SetError("dkDeviceCreate failed"); return nullptr; }
    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm, g_device);
    // Z-cull off: the renderer moves between dozens of depth buffers a frame,
    // and console run 13 (Z-cull on) also showed walls missing besides the
    // silver fog. The GPU (about 10 ms a frame) is not the bottleneck; the
    // executor is, so Z-cull stays off.
    qm.flags = DkQueueFlags_Graphics | DkQueueFlags_Compute | DkQueueFlags_HighPrio | DkQueueFlags_DisableZcull;
    qm.commandMemorySize = 4u << 20;
    qm.flushThreshold = 1u << 20;
    g_queue = dkQueueCreate(&qm);
    if (!g_queue) { SDL_SetError("dkQueueCreate failed"); return nullptr; }
    DkMemBlockMaker mm;
    dkMemBlockMakerDefaults(&mm, g_device,
                            Align(kMaxImages * sizeof(DkImageDescriptor) + kMaxSamplers * sizeof(DkSamplerDescriptor),
                                  DK_MEMBLOCK_ALIGNMENT));
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    g_desc_mem = dkMemBlockCreate(&mm);
    for (uint32_t i = kMaxImages; i-- > 0;) g_free_images.push_back(i);
    for (uint32_t i = kMaxSamplers; i-- > 0;) g_free_samplers.push_back(i);
    device.props = SDL_CreateProperties();
    SDL_SetStringProperty(device.props, SDL_PROP_GPU_DEVICE_NAME_STRING, "NVIDIA Tegra X1 (deko3d)");
    SDL_SetStringProperty(device.props, SDL_PROP_GPU_DEVICE_DRIVER_NAME_STRING, "deko3d");
    SDL_SetStringProperty(device.props, SDL_PROP_GPU_DEVICE_DRIVER_INFO_STRING, "reSOT SDL GPU subset on deko3d");
    {
        // The stand-ins for a sampler binding that has no descriptor.
        SDL_GPUTextureCreateInfo ti = {};
        ti.type = SDL_GPU_TEXTURETYPE_2D;
        ti.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        ti.width = ti.height = 1;
        ti.layer_count_or_depth = ti.num_levels = 1;
        SDL_GPUTexture* t = SDL_CreateGPUTexture(&device, &ti);
        g_dummy_image = t ? t->desc : -1;
        ti.type = SDL_GPU_TEXTURETYPE_CUBE;
        ti.layer_count_or_depth = 6;
        SDL_GPUTexture* cube = SDL_CreateGPUTexture(&device, &ti);
        g_dummy_cube = cube ? cube->desc : -1;
        SDL_GPUSamplerCreateInfo si = {};
        SDL_GPUSampler* sm = SDL_CreateGPUSampler(&device, &si);
        g_dummy_sampler = sm ? sm->desc : -1;
    }
    g_dump_start = armGetSystemTick();
    if (const char* e = std::getenv("RESOT_FRAME_DUMP"))
        for (const char* p = e; *p;) {
            g_dump_secs.push_back(unsigned(std::strtoul(p, nullptr, 10)));
            p = std::strchr(p, ',');
            if (!p) break;
            p++;
        }
    Log("device and queue ready; %u image and %u sampler descriptors", kMaxImages, kMaxSamplers);
    return &device;
}

void SDL_DestroyGPUDevice(SDL_GPUDevice*) {
    if (!g_device) return;
    QueueIdle("device teardown");
}

const char* SDL_GetGPUDeviceDriver(SDL_GPUDevice*) { return "vulkan"; }
SDL_PropertiesID SDL_GetGPUDeviceProperties(SDL_GPUDevice* d) { return d ? d->props : 0; }

bool SDL_GPUTextureSupportsFormat(SDL_GPUDevice*, SDL_GPUTextureFormat format, SDL_GPUTextureType type,
                                  SDL_GPUTextureUsageFlags) {
    return ImageFormat(format) != DkImageFormat_None &&
           (type == SDL_GPU_TEXTURETYPE_2D || type == SDL_GPU_TEXTURETYPE_CUBE);
}

// ── window ──

bool SDL_ClaimWindowForGPUDevice(SDL_GPUDevice*, SDL_Window* window) {
    g_window = window;
    return CreateSwapchain(window) || SDL_SetError("swapchain creation failed");
}
void SDL_ReleaseWindowFromGPUDevice(SDL_GPUDevice*, SDL_Window*) { DestroySwapchain(); }
bool SDL_WindowSupportsGPUPresentMode(SDL_GPUDevice*, SDL_Window*, SDL_GPUPresentMode mode) {
    return mode == SDL_GPU_PRESENTMODE_VSYNC || mode == SDL_GPU_PRESENTMODE_IMMEDIATE;
}
bool SDL_WindowSupportsGPUSwapchainComposition(SDL_GPUDevice*, SDL_Window*, SDL_GPUSwapchainComposition c) {
    return c == SDL_GPU_SWAPCHAINCOMPOSITION_SDR;
}
bool SDL_SetGPUSwapchainParameters(SDL_GPUDevice*, SDL_Window*, SDL_GPUSwapchainComposition c, SDL_GPUPresentMode mode) {
    if (c != SDL_GPU_SWAPCHAINCOMPOSITION_SDR) return SDL_SetError("SDR only");
    g_swap_interval = mode == SDL_GPU_PRESENTMODE_VSYNC ? 1 : 0;
    if (g_swapchain) dkSwapchainSetSwapInterval(g_swapchain, g_swap_interval);
    return true;
}
SDL_GPUTextureFormat SDL_GetGPUSwapchainTextureFormat(SDL_GPUDevice*, SDL_Window*) {
    return SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
}

// ── resources ──

SDL_GPUTexture* SDL_CreateGPUTexture(SDL_GPUDevice*, const SDL_GPUTextureCreateInfo* ci) {
    DkImageFormat fmt = ImageFormat(ci->format);
    if (fmt == DkImageFormat_None) { SDL_SetError("texture format %d unsupported", int(ci->format)); return nullptr; }
    auto* t = new SDL_GPUTexture();
    t->format = ci->format;
    t->dk_format = fmt;
    t->w = ci->width; t->h = ci->height;
    t->cube = ci->type == SDL_GPU_TEXTURETYPE_CUBE;
    t->layers = t->cube ? 6 : 1;
    t->levels = std::max<uint32_t>(1, ci->num_levels);
    t->swapchain = false;
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, g_device);
    lm.type = t->cube ? DkImageType_Cubemap : DkImageType_2D;
    lm.format = fmt;
    lm.dimensions[0] = t->w;
    lm.dimensions[1] = t->h;
    lm.dimensions[2] = t->cube ? 6 : 1;
    lm.mipLevels = t->levels;
    if (ci->usage & (SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET))
        lm.flags |= DkImageFlags_UsageRender;
    // No hardware compression on any image: sampled textures receive
    // copy-engine uploads and 2D-engine mip blits (compressed, the first
    // in-game frames came out flat and untextured), and render targets are
    // copied into textures by the copy engine. Neither engine keeps a
    // compressed image consistent; it costs bandwidth, not correctness.
    if (!IsDepth(ci->format)) lm.flags |= DkImageFlags_Usage2DEngine;   // copies, blits, mipmaps
    dkImageLayoutInitialize(&t->layout, &lm);
    t->mem = HeapTake(kHeapImage, uint32_t(dkImageLayoutGetSize(&t->layout)), dkImageLayoutGetAlignment(&t->layout));
    if (!t->mem) { delete t; SDL_SetError("out of image memory"); return nullptr; }
    dkImageInitialize(&t->image, &t->layout, t->mem.block, t->mem.offset);
    if (ci->usage & (SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
        std::lock_guard<std::recursive_mutex> hold(g_res_lock);
        g_new_targets.push_back(t);
    }
    if (ci->usage & SDL_GPU_TEXTUREUSAGE_SAMPLER) {
        t->desc = TakeSlot(g_free_images);
        if (t->desc < 0) { HeapGiveLater(t->mem); delete t; SDL_SetError("out of image descriptors"); return nullptr; }
        DkImageView v;
        dkImageViewDefaults(&v, &t->image);
        dkImageDescriptorInitialize(&ImageDescriptors()[t->desc], &v, false, false);
        g_desc_gen++;
        g_stats.textures_made++;
    }
    return t;
}

void SDL_ReleaseGPUTexture(SDL_GPUDevice*, SDL_GPUTexture* t) {
    if (!t || t->swapchain) return;
    {
        std::lock_guard<std::recursive_mutex> hold(g_res_lock);
        g_new_targets.erase(std::remove(g_new_targets.begin(), g_new_targets.end(), t), g_new_targets.end());
    }
    Alloc mem = t->mem;
    int desc = t->desc;
    RetireLater([mem, desc] {
        g_heaps[kHeapImage].Give(mem);
        if (desc >= 0) g_free_images.push_back(uint32_t(desc));
    });
    delete t;
}

SDL_GPUSampler* SDL_CreateGPUSampler(SDL_GPUDevice*, const SDL_GPUSamplerCreateInfo* ci) {
    DkSampler s;
    dkSamplerDefaults(&s);
    s.minFilter = ci->min_filter == SDL_GPU_FILTER_LINEAR ? DkFilter_Linear : DkFilter_Nearest;
    s.magFilter = ci->mag_filter == SDL_GPU_FILTER_LINEAR ? DkFilter_Linear : DkFilter_Nearest;
    s.mipFilter = ci->mipmap_mode == SDL_GPU_SAMPLERMIPMAPMODE_LINEAR ? DkMipFilter_Linear : DkMipFilter_Nearest;
    s.wrapMode[0] = Wrap(ci->address_mode_u);
    s.wrapMode[1] = Wrap(ci->address_mode_v);
    s.wrapMode[2] = Wrap(ci->address_mode_w);
    s.lodBias = ci->mip_lod_bias;
    s.lodClampMin = ci->min_lod;
    s.lodClampMax = ci->max_lod > 0 ? ci->max_lod : 1000.0f;
    s.compareEnable = ci->enable_compare;
    s.compareOp = Compare(ci->compare_op);
    s.maxAnisotropy = ci->enable_anisotropy ? std::max(1.0f, ci->max_anisotropy) : 1.0f;
    auto* out = new SDL_GPUSampler();
    out->aniso = uint8_t(std::min(16.0f, s.maxAnisotropy));
    out->lin = ci->min_filter == SDL_GPU_FILTER_LINEAR;
    out->desc = TakeSlot(g_free_samplers);
    if (out->desc < 0) { delete out; SDL_SetError("out of sampler descriptors"); return nullptr; }
    dkSamplerDescriptorInitialize(&SamplerDescriptors()[out->desc], &s);
    g_desc_gen++;
    g_stats.samplers_made++;
    return out;
}

void SDL_ReleaseGPUSampler(SDL_GPUDevice*, SDL_GPUSampler* s) {
    if (!s) return;
    int desc = s->desc;
    RetireLater([desc] { g_free_samplers.push_back(uint32_t(desc)); });
    delete s;
}

SDL_GPUBuffer* SDL_CreateGPUBuffer(SDL_GPUDevice*, const SDL_GPUBufferCreateInfo* ci) {
    auto* b = new SDL_GPUBuffer();
    b->size = ci->size;
    b->mem = HeapTake(kHeapBuffer, ci->size, 256);
    if (!b->mem) { delete b; SDL_SetError("out of buffer memory"); return nullptr; }
    return b;
}

void SDL_ReleaseGPUBuffer(SDL_GPUDevice*, SDL_GPUBuffer* b) {
    if (!b) return;
    HeapGiveLater(b->mem);
    delete b;
}

SDL_GPUTransferBuffer* SDL_CreateGPUTransferBuffer(SDL_GPUDevice*, const SDL_GPUTransferBufferCreateInfo* ci) {
    auto* t = new SDL_GPUTransferBuffer();
    t->size = ci->size;
    t->download = ci->usage == SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    SDL_GPUTransferBuffer::Backing b;
    b.mem = HeapTake(kHeapTransfer, ci->size, 256);
    if (!b.mem) { delete t; SDL_SetError("out of transfer memory"); return nullptr; }
    t->backings.push_back(b);
    return t;
}

void SDL_ReleaseGPUTransferBuffer(SDL_GPUDevice*, SDL_GPUTransferBuffer* t) {
    if (!t) return;
    // Command buffers recorded with it still point at its backings: freed
    // once they are done, as its memory is.
    RetireLater([t] {
        for (auto& b : t->backings) g_heaps[kHeapTransfer].Give(b.mem);
        delete t;
    });
}

// cycle: a backing the GPU may still read (or write) is set aside for a free one.
void* SDL_MapGPUTransferBuffer(SDL_GPUDevice*, SDL_GPUTransferBuffer* t, bool cycle) {
    PollFences();
    uint64_t completed;
    { std::lock_guard<std::recursive_mutex> hold(g_res_lock); completed = g_completed; }
    // Uploads are staged when recorded (Stage), so their one backing is never
    // still needed by the GPU: only downloads cycle.
    if (t->download && cycle && t->backings[t->current].last_use > completed) {
        size_t pick = t->backings.size();
        for (size_t i = 0; i < t->backings.size(); i++)
            if (t->backings[i].last_use <= completed) { pick = i; break; }
        if (pick == t->backings.size()) {
            SDL_GPUTransferBuffer::Backing b;
            b.mem = HeapTake(kHeapTransfer, t->size, 256);
            if (!b.mem) return nullptr;
            t->backings.push_back(b);
        }
        t->current = pick;
    }
    auto& b = t->backings[t->current];
    if (t->download) armDCacheFlush(b.mem.cpu(), b.mem.size);   // drop stale lines before reading
    return b.mem.cpu();
}

void SDL_UnmapGPUTransferBuffer(SDL_GPUDevice*, SDL_GPUTransferBuffer* t) {
    // Uploads: the GPU never reads this memory (Stage copies out of it and
    // flushes what it copied), so nothing to flush here.
    (void)t;
}

// ── shaders and pipelines ──

static SDL_GPUShader* MakeShader(const std::vector<uint8_t>& dksh, SDL_GPUShaderStage stage, uint32_t cube_slots,
                                 uint32_t flat_slots) {
    auto* s = new SDL_GPUShader();
    s->stage = stage;
    s->cube_slots = cube_slots;
    s->flat_slots = flat_slots;
    if (dksh.empty() || !LoadShader(dksh, s->shader, s->code)) {
        delete s;
        return nullptr;
    }
    DkshHeader h;
    std::memcpy(&h, dksh.data(), sizeof h);
    s->code_sz = h.code_sz;
    if (h.programs_off + 12 <= dksh.size()) std::memcpy(&s->gprs, dksh.data() + h.programs_off + 8, 4);
    return s;
}

// RE-SoT (run 30): a second shader cache keyed on what the renderer translates
// from (a vertex program's GLSL, a combiner key; nv2a_hw_native.inc), not on
// SPIRV-Cross's output. dk1-*.dksh is found only after GLSL -> SPIR-V
// (glslang), spirv-opt and SPIR-V -> GLSL, which ran for every shader every
// session: 1.6 s of pipeline building on the console before the first enemy
// (console run 29, "pipelines 1580 ms"), with every new draw on the reference
// programs meanwhile (a 983 ms GPU frame). The caller sets g_resot_src_key
// around one shader creation: a hit is read straight from src1-*.bin; a miss
// compiles as usual and writes it. 0: no source cache.
extern "C" { __thread uint64_t g_resot_src_key = 0; }
struct SrcCacheHeader { uint32_t magic, cube_slots, flat_slots, dksh_size; };
constexpr uint32_t kSrcCacheMagic = 0x31435352u;   // "RSC1"
static void SrcCachePath(char* path, size_t cap, uint64_t key, bool vertex) {
    std::snprintf(path, cap, "shadercache/src1-%c-%016llx.bin", vertex ? 'v' : 'f', (unsigned long long)key);
}
// RE-SoT (console run 49, 2026-12-06): stutters of 100-200 ms kept lining up with
// "translated vertex" lines although most of those programs were source-cache hits:
// every hit (and every miss) was an fopen in a FAT directory of 500+ files on the
// SD card, on whichever thread asked, the executor included. The src1-*.bin files
// (~0.6 MB) are now read into memory once, by a low-priority thread on core 2 at
// the first lookup; lookups after that never touch the card (a key the index does
// not hold is a miss without an fopen), new entries are added as they are written.
// Until the preload has finished, lookups read the file as before. Lookups slower
// than 2 ms are logged ([SHC]).
static std::mutex s_src_mem_lock;
static std::map<std::pair<uint64_t, bool>, std::vector<uint8_t>> s_src_mem;
static std::atomic<int> s_src_mem_state{0};   // 0 not started, 1 loading, 2 complete
static unsigned PackLoad(size_t& bytes);
static void* SrcPreloadMain(void*) {
    s32 prio = 0x3B;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, 0x4);
    if (prio < 0x3F) svcSetThreadPriority(CUR_THREAD_HANDLE, (u32)(prio + 1));
    unsigned files = 0;
    size_t bytes = 0;
    u64 t0 = armGetSystemTick();
    bool ok = false;
    const unsigned packed = PackLoad(bytes);   // RE-SoT (2026-12-23): shaders.pack first, files win
    if (DIR* d = opendir("shadercache")) {
        ok = true;
        while (struct dirent* e = readdir(d)) {
            char kind = 0;
            unsigned long long key = 0;
            if (std::sscanf(e->d_name, "src1-%c-%16llx.bin", &kind, &key) != 2 || (kind != 'v' && kind != 'f')) continue;
            if (std::strstr(e->d_name, ".tmp")) continue;
            char path[300];
            std::snprintf(path, sizeof path, "shadercache/%s", e->d_name);
            FILE* f = std::fopen(path, "rb");
            if (!f) continue;
            std::vector<uint8_t> data;
            uint8_t buf[16384];
            size_t n;
            while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) data.insert(data.end(), buf, buf + n);
            std::fclose(f);
            if (data.size() < sizeof(SrcCacheHeader)) continue;
            bytes += data.size();
            files++;
            std::lock_guard<std::mutex> hold(s_src_mem_lock);
            s_src_mem[std::make_pair((uint64_t)key, kind == 'v')] = std::move(data);
        }
        closedir(d);
    }
    // Complete only if the whole directory was read: then a key it lacks is a miss.
    s_src_mem_state.store(ok ? 2 : 0);
    std::fprintf(stderr, "[SHC] shader source cache in memory: %u packed, %u files, %zu KB, %.0f ms%s\n", packed, files, bytes >> 10,
                 armTicksToNs(armGetSystemTick() - t0) / 1e6, ok ? "" : " (no directory: files are read as before)");
    return nullptr;
}
static void SrcPreloadStart() {
    int expected = 0;
    if (!s_src_mem_state.compare_exchange_strong(expected, 1)) return;
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 256u << 10);
    if (pthread_create(&t, &a, SrcPreloadMain, nullptr) == 0) pthread_detach(t);
    else s_src_mem_state.store(0);
    pthread_attr_destroy(&a);
}
static SDL_GPUShader* SrcShaderFromBytes(const uint8_t* p, size_t size, bool vertex) {
    SrcCacheHeader h{};
    if (size < sizeof h) return nullptr;
    std::memcpy(&h, p, sizeof h);
    if (h.magic != kSrcCacheMagic || h.dksh_size <= sizeof(DkshHeader) || h.dksh_size >= (16u << 20) ||
        size < sizeof h + h.dksh_size)
        return nullptr;
    std::vector<uint8_t> dksh(p + sizeof h, p + sizeof h + h.dksh_size);
    return MakeShader(dksh, vertex ? SDL_GPU_SHADERSTAGE_VERTEX : SDL_GPU_SHADERSTAGE_FRAGMENT, h.cube_slots,
                      h.flat_slots);
}
// RE-SoT (2026-12-23, ported from reWW): first-run shader preparation
// (prepare_switch.c). Blocks until the source-cache index is in memory, so a key
// it lacks is a real miss.
extern "C" void resot_dk_src_cache_wait(void) {
    SrcPreloadStart();
    while (s_src_mem_state.load() == 1) svcSleepThread(2000000ll);
}
// shadercache/shaders.pack holds every prepared program in one file: reading
// hundreds back as single files took ~3 ms each at every boot. "RSPACK1" + NUL,
// then records of {key, vertex, size, checksum, 0} and the bytes of a src1-*.bin.
// Records are only appended; a record cut off by a crash or a power-off ends the
// file there and is written over by the next one. The same key again: the later
// record wins. Programs compiled while playing still go to src1-*.bin files.
struct PackRecord { uint64_t key; uint32_t vertex, size, sum, zero; };
static_assert(sizeof(PackRecord) == 24);
static const char kPackPath[] = "shadercache/shaders.pack";
static const char kPackMagic[8] = {'R', 'S', 'P', 'A', 'C', 'K', '1', 0};
static std::mutex s_pack_lock;
static FILE* s_pack;             // open only while programs are being prepared
static long s_pack_end = 0;      // length of the valid part
static unsigned s_pack_unsaved = 0;
static uint32_t PackSum(const uint8_t* p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
static unsigned PackLoad(size_t& bytes) {
    std::lock_guard<std::mutex> hold(s_pack_lock);
    s_pack_end = 0;
    FILE* f = std::fopen(kPackPath, "rb");
    if (!f) return 0;
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> all(n > 0 ? size_t(n) : 0);
    if (!all.empty()) {
        std::setvbuf(f, nullptr, _IONBF, 0);
        if (std::fread(all.data(), 1, all.size(), f) != all.size()) all.clear();
    }
    std::fclose(f);
    if (all.size() < 8 || std::memcmp(all.data(), kPackMagic, 8)) return 0;
    size_t at = 8;
    unsigned count = 0;
    while (at + sizeof(PackRecord) <= all.size()) {
        PackRecord r;
        std::memcpy(&r, all.data() + at, sizeof r);
        const uint8_t* p = all.data() + at + sizeof r;
        if (r.vertex > 1 || r.zero || r.size < sizeof(SrcCacheHeader) || r.size > (16u << 20) ||
            r.size > all.size() - at - sizeof r || PackSum(p, r.size) != r.sum)
            break;
        {
            std::lock_guard<std::mutex> mem(s_src_mem_lock);
            s_src_mem[std::make_pair(r.key, r.vertex != 0)] = std::vector<uint8_t>(p, p + r.size);
        }
        at += sizeof r + r.size;
        bytes += r.size;
        count++;
    }
    s_pack_end = long(at);
    if (at != all.size())
        std::fprintf(stderr, "[SHC] shaders.pack: %zu bytes after the last good record are ignored\n", all.size() - at);
    return count;
}
static void PackClose() {   // s_pack_lock held
    if (s_pack) { std::fclose(s_pack); s_pack = nullptr; }
    s_pack_unsaved = 0;
}
static bool PackStore(uint64_t key, bool vertex, std::vector<uint8_t>&& data) {
    bool ok = false;
    {
        std::lock_guard<std::mutex> hold(s_pack_lock);
        if (!s_pack) {
            s_pack = s_pack_end >= 8 ? std::fopen(kPackPath, "r+b") : std::fopen(kPackPath, "wb");
            if (s_pack && s_pack_end < 8) {
                if (std::fwrite(kPackMagic, 1, 8, s_pack) == 8) s_pack_end = 8;
                else PackClose();
            }
            if (s_pack) std::fseek(s_pack, s_pack_end, SEEK_SET);
        }
        if (s_pack) {
            PackRecord r{key, vertex ? 1u : 0u, uint32_t(data.size()), PackSum(data.data(), data.size()), 0};
            ok = std::fwrite(&r, sizeof r, 1, s_pack) == 1 &&
                 std::fwrite(data.data(), 1, data.size(), s_pack) == data.size();
            if (ok) {
                s_pack_end += long(sizeof r + data.size());
                if (++s_pack_unsaved >= 24) PackClose();   // the SD card keeps what is closed
            } else {
                PackClose();   // the next one is written over the half record
            }
        }
    }
    std::lock_guard<std::mutex> mem(s_src_mem_lock);
    s_src_mem[std::make_pair(key, vertex)] = std::move(data);
    return ok;
}
// Preparation at boot (prepare_switch.c; no device needed). The caller's thread
// makes GLSL of the SPIR-V, a second one turns that into DKSH with uam (the slower
// half) and stores it.
struct PrepJob { uint64_t key; bool vertex; int banjo; uint32_t cube_slots, flat_slots; std::string glsl; };
static std::mutex s_prep_lock;
static std::condition_variable s_prep_cond;
static std::deque<PrepJob> s_prep_jobs;
static bool s_prep_end = false;
static std::atomic<unsigned> s_prep_done{0}, s_prep_failed{0};
static std::atomic<uint64_t> s_prep_uam_ns{0};
static pthread_t s_prep_thread;
static bool s_prep_running = false;
static bool PrepCompile(PrepJob& j) {
    const u64 t0 = armGetSystemTick();
    g_resot_uam_banjo = j.banjo;
    std::vector<uint8_t> dksh = Dksh(j.glsl, j.vertex, false);
    g_resot_uam_banjo = -1;
    s_prep_uam_ns += armTicksToNs(armGetSystemTick() - t0);
    if (dksh.size() <= sizeof(DkshHeader)) return false;
    SrcCacheHeader h{kSrcCacheMagic, j.cube_slots, j.flat_slots, uint32_t(dksh.size())};
    std::vector<uint8_t> data(sizeof h + dksh.size());
    std::memcpy(data.data(), &h, sizeof h);
    std::memcpy(data.data() + sizeof h, dksh.data(), dksh.size());
    PackStore(j.key, j.vertex, std::move(data));
    return true;
}
static void* PrepMain(void*) {
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, 1, 0x2);
    for (;;) {
        PrepJob j;
        {
            std::unique_lock<std::mutex> hold(s_prep_lock);
            s_prep_cond.wait(hold, [] { return s_prep_end || !s_prep_jobs.empty(); });
            if (s_prep_jobs.empty()) return nullptr;
            j = std::move(s_prep_jobs.front());
            s_prep_jobs.pop_front();
        }
        s_prep_cond.notify_all();
        if (!PrepCompile(j)) s_prep_failed++;
        s_prep_done++;
    }
}
extern "C" void resot_dk_prep_begin(void) {
    pthread_attr_t a;
    s_prep_end = false;
    s_prep_done = s_prep_failed = 0;
    s_prep_uam_ns = 0;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 8u << 20);   // Mesa/uam recurse deeply
    s_prep_running = pthread_create(&s_prep_thread, &a, PrepMain, nullptr) == 0;
    pthread_attr_destroy(&a);
}
// Waits for what is queued (drop: forget it), saves the pack.
extern "C" unsigned resot_dk_prep_end(int drop, unsigned* failed, double* uam_seconds) {
    if (s_prep_running) {
        {
            std::lock_guard<std::mutex> hold(s_prep_lock);
            if (drop) s_prep_jobs.clear();
            s_prep_end = true;
        }
        s_prep_cond.notify_all();
        pthread_join(s_prep_thread, nullptr);
        s_prep_running = false;
    }
    {
        std::lock_guard<std::mutex> hold(s_pack_lock);
        PackClose();
    }
    if (failed) *failed = s_prep_failed.load();
    if (uam_seconds) *uam_seconds = double(s_prep_uam_ns.load()) / 1e9;
    return s_prep_done.load() - s_prep_failed.load();
}
extern "C" unsigned resot_dk_prep_count(void) { return s_prep_done.load(); }
static int PrepQueue(PrepJob&& j) {
    if (!s_prep_running) {
        const bool ok = PrepCompile(j);
        s_prep_done++;
        if (!ok) s_prep_failed++;
        return ok;
    }
    {
        std::unique_lock<std::mutex> hold(s_prep_lock);
        s_prep_cond.wait(hold, [] { return s_prep_jobs.size() < 6; });
        s_prep_jobs.push_back(std::move(j));
    }
    s_prep_cond.notify_all();
    return 1;
}
// 1 queued (or compiled here when there is no second thread), 0 failed.
extern "C" int resot_dk_prep_spirv(const uint32_t* code, size_t bytes, int vertex, uint64_t key, int banjo) {
    std::string error;
    PrepJob j{key, vertex != 0, banjo, 0, 0, {}};
    if (!code || bytes < 20 || bytes % 4 || !key) return 0;
    j.glsl = ToGlsl(code, bytes / 4, vertex != 0, error, &j.cube_slots, &j.flat_slots);
    if (j.glsl.empty()) return 0;
    return PrepQueue(std::move(j));
}
// Is key in the source cache? 1 yes, 0 no (the index is complete), -1 not known
// yet (the preload has not finished). Never touches the SD card.
extern "C" int resot_dk_src_cache_known(uint64_t key, int vertex) {
    SrcPreloadStart();
    if (s_src_mem_state.load() != 2) return -1;
    std::lock_guard<std::mutex> hold(s_src_mem_lock);
    return s_src_mem.count(std::make_pair(key, vertex != 0)) ? 1 : 0;
}
extern "C" SDL_GPUShader* resot_dk_shader_from_src_cache(uint64_t key, int vertex) {
    const u64 t0 = armGetSystemTick();
    const char* how = "file";
    SDL_GPUShader* s = nullptr;
    SrcPreloadStart();
    {
        std::unique_lock<std::mutex> hold(s_src_mem_lock);
        auto it = s_src_mem.find(std::make_pair(key, vertex != 0));
        if (it != s_src_mem.end()) {
            std::vector<uint8_t> copy = it->second;
            hold.unlock();
            how = "memory";
            s = SrcShaderFromBytes(copy.data(), copy.size(), vertex != 0);
            goto done;
        }
    }
    if (s_src_mem_state.load() == 2) { how = "miss (index)"; goto done; }
    {
        char path[128];
        SrcCachePath(path, sizeof path, key, vertex != 0);
        if (FILE* f = std::fopen(path, "rb")) {
            std::vector<uint8_t> data;
            uint8_t buf[16384];
            size_t n;
            while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) data.insert(data.end(), buf, buf + n);
            std::fclose(f);
            s = SrcShaderFromBytes(data.data(), data.size(), vertex != 0);
        } else {
            how = "miss (file)";
        }
    }
done:
    {
        const double ms = armTicksToNs(armGetSystemTick() - t0) / 1e6;
        static std::atomic<int> told{0};
        if (ms >= 2.0 && told.fetch_add(1) < 48)
            std::fprintf(stderr, "[SHC] %s %016llx: %s, %.1f ms\n", vertex ? "vertex" : "fragment",
                         (unsigned long long)key, how, ms);
    }
    return s;
}

SDL_GPUShader* SDL_CreateGPUShader(SDL_GPUDevice*, const SDL_GPUShaderCreateInfo* ci) {
    if (ci->format != SDL_GPU_SHADERFORMAT_SPIRV || ci->code_size < 20 || ci->code_size % 4) {
        SDL_SetError("SPIR-V shaders only");
        return nullptr;
    }
    bool vertex = ci->stage == SDL_GPU_SHADERSTAGE_VERTEX;
    std::string error;
    uint32_t cube_slots = 0, flat_slots = 0;
    std::string glsl = ToGlsl(reinterpret_cast<const uint32_t*>(ci->code), ci->code_size / 4, vertex, error,
                              &cube_slots, &flat_slots);
    if (glsl.empty()) {
        Log("SPIRV-Cross failed (%s, %s): %s", ci->entrypoint ? ci->entrypoint : "?", vertex ? "vertex" : "fragment",
            error.c_str());
        SDL_SetError("SPIR-V to GLSL failed");
        return nullptr;
    }
    std::vector<uint8_t> dksh = Dksh(glsl, vertex);
    SDL_GPUShader* s = MakeShader(dksh, ci->stage, cube_slots, flat_slots);
    if (!s) {
        SDL_SetError("DKSH compilation failed");
        return nullptr;
    }
    if (const uint64_t key = g_resot_src_key) {
        char path[128], tmp[136];
        SrcCachePath(path, sizeof path, key, vertex);
        std::snprintf(tmp, sizeof tmp, "%s.tmp", path);
        if (FILE* f = std::fopen(tmp, "wb")) {
            SrcCacheHeader h{kSrcCacheMagic, cube_slots, flat_slots, uint32_t(dksh.size())};
            bool ok = std::fwrite(&h, sizeof h, 1, f) == 1 && std::fwrite(dksh.data(), 1, dksh.size(), f) == dksh.size();
            ok = std::fclose(f) == 0 && ok;
            if (!ok || std::rename(tmp, path) != 0) std::remove(tmp);
            else {   // RE-SoT: the in-memory index stays complete
                std::vector<uint8_t> data(sizeof h + dksh.size());
                std::memcpy(data.data(), &h, sizeof h);
                std::memcpy(data.data() + sizeof h, dksh.data(), dksh.size());
                std::lock_guard<std::mutex> hold(s_src_mem_lock);
                s_src_mem[std::make_pair(key, vertex)] = std::move(data);
            }
        }
    }
    return s;
}

void SDL_ReleaseGPUShader(SDL_GPUDevice*, SDL_GPUShader* s) { delete s; }   // code lives while pipelines use it

SDL_GPUGraphicsPipeline* SDL_CreateGPUGraphicsPipeline(SDL_GPUDevice*, const SDL_GPUGraphicsPipelineCreateInfo* ci) {
    if (!ci->vertex_shader || !ci->fragment_shader) { SDL_SetError("pipeline without shaders"); return nullptr; }
    auto* p = new SDL_GPUGraphicsPipeline();
    p->vs = ci->vertex_shader->shader;
    p->fs = ci->fragment_shader->shader;
    p->vs_code = ci->vertex_shader->code;
    p->fs_code = ci->fragment_shader->code;
    p->fs_cube_slots = ci->fragment_shader->cube_slots;
    p->fs_sz = ci->fragment_shader->code_sz;
    p->fs_gprs = ci->fragment_shader->gprs;
    p->fs_flat_slots = ci->fragment_shader->flat_slots;
    p->prim = Primitive(ci->primitive_type);

    const SDL_GPURasterizerState& r = ci->rasterizer_state;
    dkRasterizerStateDefaults(&p->rs);
    p->rs.cullMode = r.cull_mode == SDL_GPU_CULLMODE_BACK ? DkFace_Back
                   : r.cull_mode == SDL_GPU_CULLMODE_FRONT ? DkFace_Front : DkFace_None;
    p->rs.frontFace = r.front_face == SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE ? DkFrontFace_CCW : DkFrontFace_CW;
    p->rs.depthClampEnable = r.enable_depth_clip ? 0 : 1;
    p->rs.polygonModeFront = p->rs.polygonModeBack =
        r.fill_mode == SDL_GPU_FILLMODE_LINE ? DkPolygonMode_Line : DkPolygonMode_Fill;
    p->depth_bias = r.enable_depth_bias;
    p->rs.depthBiasEnableMask = r.enable_depth_bias ? DkPolygonFlag_All : 0;
    p->bias_constant = r.depth_bias_constant_factor;
    p->bias_clamp = r.depth_bias_clamp;
    p->bias_slope = r.depth_bias_slope_factor;

    const SDL_GPUDepthStencilState& d = ci->depth_stencil_state;
    dkDepthStencilStateDefaults(&p->ds);
    bool has_depth = ci->target_info.has_depth_stencil_target;
    p->ds.depthTestEnable = has_depth && d.enable_depth_test;
    p->ds.depthWriteEnable = has_depth && d.enable_depth_write;
    p->ds.depthCompareOp = Compare(d.compare_op);
    p->ds.stencilTestEnable = has_depth && d.enable_stencil_test;
    p->ds.stencilFrontFailOp = Stencil(d.front_stencil_state.fail_op);
    p->ds.stencilFrontPassOp = Stencil(d.front_stencil_state.pass_op);
    p->ds.stencilFrontDepthFailOp = Stencil(d.front_stencil_state.depth_fail_op);
    p->ds.stencilFrontCompareOp = Compare(d.front_stencil_state.compare_op);
    p->ds.stencilBackFailOp = Stencil(d.back_stencil_state.fail_op);
    p->ds.stencilBackPassOp = Stencil(d.back_stencil_state.pass_op);
    p->ds.stencilBackDepthFailOp = Stencil(d.back_stencil_state.depth_fail_op);
    p->ds.stencilBackCompareOp = Compare(d.back_stencil_state.compare_op);
    p->stencil_compare_mask = d.compare_mask;
    p->stencil_write_mask = d.write_mask;

    dkColorStateDefaults(&p->cs);
    dkColorWriteStateDefaults(&p->cws);
    dkBlendStateDefaults(&p->bs);
    if (ci->target_info.num_color_targets) {
        const SDL_GPUColorTargetBlendState& b = ci->target_info.color_target_descriptions[0].blend_state;
        dkColorStateSetBlendEnable(&p->cs, 0, b.enable_blend);
        dkBlendStateSetOps(&p->bs, BlendOp(b.color_blend_op), BlendOp(b.alpha_blend_op));
        dkBlendStateSetFactors(&p->bs, Factor(b.src_color_blendfactor), Factor(b.dst_color_blendfactor),
                               Factor(b.src_alpha_blendfactor), Factor(b.dst_alpha_blendfactor));
        // SDL's R, G, B, A bits are deko3d's.
        if (b.enable_color_write_mask) dkColorWriteStateSetMask(&p->cws, 0, b.color_write_mask & 0xF);
    }

    const SDL_GPUVertexInputState& vi = ci->vertex_input_state;
    p->num_buffers = std::min<uint32_t>(vi.num_vertex_buffers, DK_MAX_VERTEX_BUFFERS);
    for (uint32_t i = 0; i < p->num_buffers; i++) {
        const auto& vb = vi.vertex_buffer_descriptions[i];
        if (vb.slot >= DK_MAX_VERTEX_BUFFERS) continue;
        p->buffers[vb.slot].stride = vb.pitch;
        p->buffers[vb.slot].divisor = vb.input_rate == SDL_GPU_VERTEXINPUTRATE_INSTANCE ? 1 : 0;
        p->num_buffers = std::max(p->num_buffers, vb.slot + 1);
    }
    p->num_attribs = 0;
    for (uint32_t i = 0; i < vi.num_vertex_attributes; i++) {
        const auto& a = vi.vertex_attributes[i];
        if (a.location >= DK_MAX_VERTEX_ATTRIBS) continue;
        DkVtxAttribSize size;
        DkVtxAttribType type;
        bool bgra = false;
        if (!VertexFormat(a.format, size, type, &bgra)) {
            delete p;
            SDL_SetError("vertex format %d unsupported", int(a.format));
            return nullptr;
        }
        DkVtxAttribState& s = p->attribs[a.location];
        std::memset(&s, 0, sizeof s);
        s.bufferId = a.buffer_slot;
        s.offset = a.offset;
        s.size = size;
        s.type = type;
        s.isBgra = bgra;
        p->num_attribs = std::max(p->num_attribs, a.location + 1);
    }
    return p;
}

void SDL_ReleaseGPUGraphicsPipeline(SDL_GPUDevice*, SDL_GPUGraphicsPipeline* p) {
    if (!p) return;
    RetireLater([p] { delete p; });
}

// ── command buffers ──

SDL_GPUCommandBuffer* SDL_AcquireGPUCommandBuffer(SDL_GPUDevice*) {
    PollFences();
    SDL_GPUCommandBuffer* c = nullptr;
    {
        std::lock_guard<std::recursive_mutex> hold(g_res_lock);
        for (auto* x : g_cmds)
            if (!x->open && !x->in_flight) { c = x; break; }
        if (!c) {
            c = new SDL_GPUCommandBuffer();
            DkCmdBufMaker m;
            dkCmdBufMakerDefaults(&m, g_device);
            m.userData = c;
            m.cbAddMem = AddCmdMemory;
            c->cb = dkCmdBufCreate(&m);
            g_cmds.push_back(c);
        }
        c->serial = g_next_serial++;
        g_open[c->serial] = false;
        c->open = true;
    }
    dkCmdBufClear(c->cb);
    c->next_chunk = 0;
    AddCmdMemory(c, c->cb, kCmdChunk);
    // This command buffer's uniform ring and upload staging sit where an
    // earlier frame's did, rewritten by the CPU since: the GPU's L2 and
    // constant caches may still hold the old lines (Ryujinx has no such
    // caches; the Tegra does). Dropped before anything here reads them.
    GpuBarrier(c, DkBarrier_None, DkInvalidateFlags_L2Cache | DkInvalidateFlags_Shader);
    if (!c->gpu_time) c->gpu_time = HeapTake(kHeapBuffer, 32, 16);
    if (c->gpu_time) {
        std::memset(c->gpu_time.cpu(), 0, 32);
        dkCmdBufReportCounter(c->cb, DkCounter_Timestamp, c->gpu_time.gpu());
    }
    if (!c->pass_time) c->pass_time = HeapTake(kHeapBuffer, SDL_GPUCommandBuffer::kPassTimes * 32, 16);
    if (c->pass_time) std::memset(c->pass_time.cpu(), 0, SDL_GPUCommandBuffer::kPassTimes * 32);
    c->pass_open = -1;
    c->pass_n = 0; c->draw_count = 0; c->index_count = 0;
    c->uniform_chunk = 0;
    c->uniform_used = 0;
    c->present_slot = -1;
    c->pipeline = nullptr;
    c->stencil_ref = 0;
    c->transfers.clear();
    c->staging_chunk = 0;
    c->staging_used = 0;
    c->staging_total = 0;
    c->ib_avail = 0;
    c->tex_known = c->tex_cube = 0;
    c->tex_gpu_valid = 0;
    c->splits = 0;
    c->pieces = 0;
    c->ring_first = ~0ull;
    c->ubo_valid[0] = c->ubo_valid[1] = 0;
    if (c->staging.size() > 4) {   // after a loading burst, keep 16 MB, not the peak
        std::lock_guard<std::recursive_mutex> hold(g_res_lock);
        for (size_t i = 4; i < c->staging.size(); i++) g_heaps[kHeapTransfer].Give(c->staging[i]);
        c->staging.resize(4);
    }
    c->desc_gen = ~0u;
    c->code_gen = ~0u;
    dkCmdBufBindImageDescriptorSet(c->cb, ImageDescriptorsGpu(), kMaxImages);
    dkCmdBufBindSamplerDescriptorSet(c->cb, SamplerDescriptorsGpu(), kMaxSamplers);
    Hazards(c, DkBarrier_None, 0);
    return c;
}

// RESOT_FRAME_DUMP="35,75,100": the presented frame at those seconds after the
// device was created, written to shots/frame-<seconds>.bmp in the working
// folder (sdmc:/switch/rePOP). Screenshots that need no screen capture.

static void WriteBmp(const char* path, const uint8_t* rgba, uint32_t w, uint32_t h) {
    FILE* f = std::fopen(path, "wb");
    if (!f) return;
    uint32_t data = w * h * 4, file = 54 + data;
    uint8_t hdr[54] = {'B', 'M'};
    auto put32 = [&](int at, uint32_t v) { std::memcpy(hdr + at, &v, 4); };
    put32(2, file); put32(10, 54); put32(14, 40); put32(18, w);
    put32(22, uint32_t(-int32_t(h)));   // top-down rows
    hdr[26] = 1; hdr[28] = 32; put32(34, data);
    // One write for the whole image: 720 row writes took ~4 s a frame on
    // the SD card (console run 22's Minus+L capture froze the game).
    std::vector<uint8_t> all(54 + size_t(data));
    std::memcpy(all.data(), hdr, 54);
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t* src = rgba + size_t(y) * w * 4;
        uint8_t* row = all.data() + 54 + size_t(y) * w * 4;
        for (uint32_t x = 0; x < w; x++) {
            row[x * 4 + 0] = src[x * 4 + 2]; row[x * 4 + 1] = src[x * 4 + 1];
            row[x * 4 + 2] = src[x * 4 + 0]; row[x * 4 + 3] = 255;
        }
    }
    std::fwrite(all.data(), 1, all.size(), f);
    std::fclose(f);
}

// Minus + L captures: frames copied to RAM at once and written by this thread,
// so the game keeps running while the SD card is busy.
struct PendingShot { char path[64]; std::vector<uint8_t> px; uint32_t w, h; };
static std::mutex g_shot_lock;
static std::condition_variable g_shot_cv;
static std::deque<PendingShot*> g_shot_queue;
static void* ShotWriter(void*) {
    for (;;) {
        PendingShot* s;
        {
            std::unique_lock<std::mutex> hold(g_shot_lock);
            g_shot_cv.wait(hold, [] { return !g_shot_queue.empty(); });
            s = g_shot_queue.front();
            g_shot_queue.pop_front();
        }
        mkdir("shots", 0755);
        WriteBmp(s->path, s->px.data(), s->w, s->h);
        Log("frame capture written: %s", s->path);
        delete s;
    }
    return nullptr;
}
static void QueueShot(const char* path, const uint8_t* rgba, uint32_t w, uint32_t h) {
    static bool started;
    if (!started) {
        started = true;
        pthread_t t;
        pthread_create(&t, nullptr, ShotWriter, nullptr);
    }
    auto* s = new PendingShot;
    std::snprintf(s->path, sizeof s->path, "%s", path);
    s->px.assign(rgba, rgba + size_t(w) * h * 4);
    s->w = w; s->h = h;
    std::lock_guard<std::mutex> hold(g_shot_lock);
    g_shot_queue.push_back(s);
    g_shot_cv.notify_one();
}

static void ClearNewTargets(SDL_GPUCommandBuffer* c) {
    std::vector<SDL_GPUTexture*> todo;
    {
        std::lock_guard<std::recursive_mutex> hold(g_res_lock);
        if (g_new_targets.empty()) return;
        todo.swap(g_new_targets);
    }
    for (SDL_GPUTexture* t : todo) {
        bool depth = IsDepth(t->format);
        for (uint32_t level = 0; level < t->levels; level++)
            for (uint32_t layer = 0; layer < t->layers; layer++) {
                DkImageView v;
                View(t, v, level, layer, true);
                uint32_t w = std::max(1u, t->w >> level), h = std::max(1u, t->h >> level);
                DkScissor sc = {0, 0, w, h};
                if (depth) {
                    dkCmdBufBindRenderTargets(c->cb, nullptr, 0, &v);
                    dkCmdBufSetScissors(c->cb, 0, &sc, 1);
                    dkCmdBufClearDepthStencil(c->cb, true, 1.0f, HasStencil(t->format) ? 0xFF : 0, 0);
                } else {
                    const DkImageView* ptr = &v;
                    dkCmdBufBindRenderTargets(c->cb, &ptr, 1, nullptr);
                    dkCmdBufSetScissors(c->cb, 0, &sc, 1);
                    dkCmdBufClearColorFloat(c->cb, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 0.0f);
                }
            }
    }
    c->splits += 2;
}

// Hands the commands recorded so far to the GPU once they have started about
// kSplitEntries GPU command entries, and keeps recording. The GPU's command
// ring holds 2048 entries; the frame that loads the 3D menu made one submit of
// 1325 (Ryujinx count) -- textures uploaded one copy pass each, mip levels
// blitted with a barrier between -- and on the console, with a frame still
// queued, the submit timed out ("kickoff FAILED: rc 0xD5C", runs 4, 5, 8, 9).
// At most one handed-over piece is left unfinished when the next is handed over.
constexpr uint32_t kSplitEntries = 192;
constexpr uint64_t kSplitRingBudget = 768;
// Earlier command buffers still on the GPU: the oldest is waited for while
// more than kRingBudget ring entries were handed over since its first piece.
constexpr uint64_t kRingBudget = 1280;
static void KeepRingRoom(SDL_GPUCommandBuffer* c) {
    for (;;) {
        SDL_GPUCommandBuffer* oldest = nullptr;
        {
            std::lock_guard<std::recursive_mutex> hold(g_res_lock);
            for (auto* x : g_cmds)
                if (x != c && x->in_flight && (!oldest || x->serial < oldest->serial)) oldest = x;
        }
        if (!oldest || oldest->ring_first == ~0ull || g_ring_entries.load() - oldest->ring_first <= kRingBudget) return;
        g_stats.inflight_waits++;
        WaitFence(&oldest->fence, "GPU command ring room");
        PollFences();
    }
}
static void SplitList(SDL_GPUCommandBuffer* c, uint32_t at = kSplitEntries) {
    if (c->splits < at) return;
    KeepRingRoom(c);
    if (c->ring_first == ~0ull) c->ring_first = g_ring_entries.load();
    DkCmdList list = dkCmdBufFinishList(c->cb);
    DkFence f;
    uint64_t start = g_ring_entries.load();
    {
        std::lock_guard<std::mutex> hold(g_queue_lock);
        if (dkQueueIsInErrorState(g_queue)) GpuStalled("queue in an error state before a split submit");
        dkQueueSubmitCommands(g_queue, list);
        dkQueueSignalFence(g_queue, &f, false);
        dkQueueFlush(g_queue);
    }
    // Pieces the GPU has finished leave the list; the oldest unfinished one
    // is waited for only while more than kSplitRingBudget ring entries were
    // handed over since it started (or the list is full). The ring holds
    // 2048; a gameplay frame uses about 30 (console run 14 waited 4.4 ms a
    // frame here, for the previous piece, every split).
    while (c->pieces && dkFenceWait(&c->piece_fence[0], 0) == DkResult_Success) {
        for (int i = 1; i < c->pieces; i++) { c->piece_fence[i - 1] = c->piece_fence[i]; c->piece_start[i - 1] = c->piece_start[i]; }
        c->pieces--;
    }
    while (c->pieces && (c->pieces == SDL_GPUCommandBuffer::kMaxPieces ||
                         g_ring_entries.load() - c->piece_start[0] > kSplitRingBudget)) {
        uint64_t t0 = armGetSystemTick();
        WaitFence(&c->piece_fence[0], "command list split");
        g_stats.wait_split_ns += armTicksToNs(armGetSystemTick() - t0);
        for (int i = 1; i < c->pieces; i++) { c->piece_fence[i - 1] = c->piece_fence[i]; c->piece_start[i - 1] = c->piece_start[i]; }
        c->pieces--;
    }
    c->piece_fence[c->pieces] = f;
    c->piece_start[c->pieces] = start;
    c->pieces++;
    c->splits = 0;
    g_stats.list_splits++;
    // What the next commands rely on, bound again in the new list: split
    // inside a render pass, draws lost bindings made before the split (the 3D
    // menu came out solid red), so nothing is left to carry over.
    dkCmdBufBindImageDescriptorSet(c->cb, ImageDescriptorsGpu(), kMaxImages);
    dkCmdBufBindSamplerDescriptorSet(c->cb, SamplerDescriptorsGpu(), kMaxSamplers);
    for (int si = 0; si < 2; si++)
        for (uint32_t slot = 0; slot < DK_NUM_UNIFORM_BUFS; slot++)
            if (c->ubo_valid[si] & (1u << slot))
                dkCmdBufBindUniformBuffer(c->cb, si ? DkStage_Fragment : DkStage_Vertex, slot, c->ubo_addr[si][slot],
                                          c->ubo_size[si][slot]);
    if (c->viewport_set) dkCmdBufSetViewports(c->cb, 0, &c->viewport, 1);
    if (c->scissor_set) dkCmdBufSetScissors(c->cb, 0, &c->scissor, 1);
    if (c->blend_set) dkCmdBufSetBlendConst(c->cb, c->blend[0], c->blend[1], c->blend[2], c->blend[3]);
    c->tex_gpu_valid = 0;   // textures again at the next draw
    c->pipeline = nullptr;  // and a pipeline (stencil reference with it) before any draw
}

// At most RESOT_FRAMES_IN_FLIGHT (default 1) earlier command buffers still on
// the GPU when another is submitted. The GPU's command ring holds 2048
// entries; heavy frames queued back to back while the GPU waited for the
// display overflowed it ("kickoff FAILED: rc 0xD5C" = timeout, with 766
// entries, console run 9). The GPU needs about a millisecond a frame here.
static void LimitInFlight(SDL_GPUCommandBuffer* c) {
    static int limit = -1;
    if (limit < 0) {
        const char* e = std::getenv("RESOT_FRAMES_IN_FLIGHT");
        // 2: the CPU builds the next frame while the GPU draws this one. Safe
        // since SplitList keeps every submit under ~250 ring entries.
        limit = e ? std::max(1, std::atoi(e)) : 2;
    }
    for (;;) {
        SDL_GPUCommandBuffer* oldest = nullptr;
        int n = 0;
        {
            std::lock_guard<std::recursive_mutex> hold(g_res_lock);
            for (auto* x : g_cmds)
                if (x != c && x->in_flight) {
                    n++;
                    if (!oldest || x->serial < oldest->serial) oldest = x;
                }
        }
        if (n < limit || !oldest) return;
        g_stats.inflight_waits++;
        WaitFence(&oldest->fence, "frames in flight");
        PollFences();
    }
}

static bool Submit(SDL_GPUCommandBuffer* c, SDL_GPUFence** out) {
    LimitInFlight(c);
    KeepRingRoom(c);
    if (c->ring_first == ~0ull) c->ring_first = g_ring_entries.load();
    // A frame dump due: copy the image about to be presented, after the work
    // that drew it, into CPU memory.
    Alloc dump;
    uint32_t dump_w = 0, dump_h = 0;
    unsigned dump_sec = 0;
    // Minus + L (input_switch.c): the next 12 presented frames, for flicker.
    static unsigned burst_left, burst_id, burst_k;
    if (g_resot_dump_request) {
        g_resot_dump_request = 0;
        if (!burst_left) {   // a press during a capture does not restart it
            burst_left = 12; burst_id++; burst_k = 0;
            Log("frame capture %u requested (12 frames)", burst_id);
        }
    }
    if (c->present_slot >= 0 && burst_left) {
        SDL_GPUTexture* t = &g_swap_tex[c->present_slot];
        dump_w = t->w; dump_h = t->h; dump_sec = 0;
        g_dump_burst_index = 0;
        g_dump_user_id = burst_id; g_dump_user_k = ++burst_k; burst_left--;
        dump = HeapTake(kHeapTransfer, dump_w * dump_h * 4, 256);
        if (dump) {
            DkImageView v;
            View(t, v, 0, 0, false);
            DkImageRect r = {0, 0, 0, dump_w, dump_h, 1};
            DkCopyBuf to = {dump.gpu(), dump_w * 4, dump_h};
            GpuBarrier(c, DkBarrier_Full, 0);
            dkCmdBufCopyImageToBuffer(c->cb, &v, &r, &to, 0);
            GpuBarrier(c, DkBarrier_Full, 0);
        }
    } else
    if (c->present_slot >= 0 && g_dump_next < g_dump_secs.size() &&
        (armGetSystemTick() - g_dump_start) >= armNsToTicks(uint64_t(g_dump_secs[g_dump_next]) * 1000000000ull)) {
        g_dump_user_id = 0;
        SDL_GPUTexture* t = &g_swap_tex[c->present_slot];
        // RESOT_FRAME_DUMP_BURST=<n>: n presented frames in a row at each
        // second (shots/frame-<s>-<k>.bmp), for flicker between frames.
        static unsigned burst = 0, burst_done = 0;
        if (!burst) {
            const char* e = std::getenv("RESOT_FRAME_DUMP_BURST");
            burst = e && std::atoi(e) > 1 ? unsigned(std::atoi(e)) : 1;
        }
        dump_w = t->w; dump_h = t->h; dump_sec = g_dump_secs[g_dump_next];
        g_dump_burst_index = burst > 1 ? burst_done + 1 : 0;
        if (++burst_done >= burst) { burst_done = 0; g_dump_next++; }
        dump = HeapTake(kHeapTransfer, dump_w * dump_h * 4, 256);
        if (dump) {
            DkImageView v;
            View(t, v, 0, 0, false);
            DkImageRect r = {0, 0, 0, dump_w, dump_h, 1};
            DkCopyBuf to = {dump.gpu(), dump_w * 4, dump_h};
            GpuBarrier(c, DkBarrier_Full, 0);
            dkCmdBufCopyImageToBuffer(c->cb, &v, &r, &to, 0);
            GpuBarrier(c, DkBarrier_Full, 0);
        }
    }
    Trace("submit", uint32_t(c->serial), uint32_t(c->present_slot));
    if (c->gpu_time) dkCmdBufReportCounter(c->cb, DkCounter_Timestamp, c->gpu_time.gpu() + 16);
    DkCmdList list = dkCmdBufFinishList(c->cb);
    for (auto* b : c->transfers) b->last_use = c->serial;
    {
        std::lock_guard<std::mutex> hold(g_queue_lock);
        if (dkQueueIsInErrorState(g_queue)) {
            GpuStalled("queue in an error state before a submit");
        } else {
            dkQueueSubmitCommands(g_queue, list);
            if (c->present_slot >= 0 && g_swapchain) dkQueuePresentImage(g_queue, g_swapchain, c->present_slot);
        }
        dkQueueSignalFence(g_queue, &c->fence, true);
        dkQueueFlush(g_queue);
        if (dkQueueIsInErrorState(g_queue)) GpuStalled("queue in an error state after a submit");
    }
    {
        std::lock_guard<std::recursive_mutex> hold(g_res_lock);
        c->open = false;
        c->in_flight = true;
    }
    // Frame-rate report every 5 s: presents per second, the longest gap
    // between two presents (hitches), and command buffers per frame.
    {
        static uint64_t window_start, last_present, worst_gap;
        static unsigned presents, submits;
        submits++;
        if (c->present_slot >= 0) {
            uint64_t now = armGetSystemTick();
            if (!window_start) window_start = last_present = now;
            if (now - last_present > worst_gap) worst_gap = now - last_present;
            last_present = now;
            presents++;
            g_resot_nx_presents++;   // the FPS counter during movies (fb_present.c)
            uint64_t span = now - window_start;
            if (span >= armNsToTicks(5000000000ull)) {
                double secs = double(armTicksToNs(span)) / 1e9;
                Log("perf: %.1f fps, worst frame %.1f ms, %.1f submits/frame", presents / secs,
                    double(armTicksToNs(worst_gap)) / 1e6, double(submits) / presents);
                // What each frame asked of the GPU, and how long the GPU took
                // (start to end of each command buffer, summed per frame).
                uint32_t lists = g_stats.gpu_lists.exchange(0);
                uint64_t gns = g_stats.gpu_ns.exchange(0);
                (void)lists;
                Log("gpu: %.1f ms/frame span, %.1f busy in passes; per frame: %.1f passes, %.1f copy passes, %.0f draws, "
                    "%.1f full barriers, %.1f fragment barriers, %.1f L2 flushes, %.1f descriptor and %.2f shader "
                    "invalidations, %.2f textures and %.2f samplers made, %.0f KB uploaded",
                    double(gns) / 1e6 / presents, g_stats.busy_ns.exchange(0) / 1e6 / presents,
                    g_stats.passes.exchange(0) / double(presents),
                    g_stats.copy_passes.exchange(0) / double(presents), g_stats.draws.exchange(0) / double(presents),
                    g_stats.full_barriers.exchange(0) / double(presents),
                    g_stats.frag_barriers.exchange(0) / double(presents),
                    g_stats.l2_flushes.exchange(0) / double(presents), g_stats.desc_inval.exchange(0) / double(presents),
                    g_stats.code_inval.exchange(0) / double(presents),
                    g_stats.textures_made.exchange(0) / double(presents),
                    g_stats.samplers_made.exchange(0) / double(presents), g_stats.upload_kb.exchange(0) / double(presents));
                {
                    uint32_t k = g_stats.kickoffs.exchange(0);
                    uint64_t ke = g_stats.kickoff_entries.exchange(0);
                    Log("entries: %.1f GPU command entries per kickoff (max %u), %.1f kickoffs and %.1f entries per "
                        "frame; per frame %.1f texture and %.1f "
                        "uniform binds, %.1f waits to keep frames in flight down, %.2f list splits (%.2f before the acquire)",
                        k ? double(ke) / k : 0.0, g_stats.kickoff_max.exchange(0), k / double(presents),
                        ke / double(presents),
                        g_stats.texture_binds.exchange(0) / double(presents),
                        g_stats.uniform_binds.exchange(0) / double(presents),
                        g_stats.inflight_waits.exchange(0) / double(presents),
                        g_stats.list_splits.exchange(0) / double(presents),
                        g_stats.early_submits.exchange(0) / double(presents));
                }
                Log("waits: %.1f ms/frame for fences (%.1f of it at list splits), %.1f ms/frame acquiring swapchain images;"
                    " longest fence wait %.1f ms (%s)",
                    g_stats.wait_fence_ns.exchange(0) / 1e6 / presents, g_stats.wait_split_ns.exchange(0) / 1e6 / presents,
                    g_stats.wait_acquire_ns.exchange(0) / 1e6 / presents, g_wait_long_ns / 1e6, g_wait_long_site);
                g_wait_long_ns = 0;
                window_start = now;
                presents = submits = 0;
                worst_gap = 0;
            }
        }
    }
    if (dump) {
        WaitFence(&c->fence, "frame dump");
        armDCacheFlush(dump.cpu(), dump.size);
        char path[64];
        mkdir("shots", 0755);
        if (g_dump_user_id) std::snprintf(path, sizeof path, "shots/burst-%u-%02u.bmp", g_dump_user_id, g_dump_user_k);
        else if (g_dump_burst_index) std::snprintf(path, sizeof path, "shots/frame-%u-%02u.bmp", dump_sec, g_dump_burst_index);
        else std::snprintf(path, sizeof path, "shots/frame-%u.bmp", dump_sec);
        if (g_dump_user_id) QueueShot(path, dump.cpu(), dump_w, dump_h);
        else {
            WriteBmp(path, dump.cpu(), dump_w, dump_h);
            Log("frame dump: %s (%ux%u)", path, dump_w, dump_h);
        }
        std::lock_guard<std::recursive_mutex> hold(g_res_lock);
        g_heaps[kHeapTransfer].Give(dump);
    }
    if (out) {
        auto* f = new SDL_GPUFence();
        f->fence = c->fence;
        f->serial = c->serial;
        *out = f;
    }
    return true;
}

// deko3d (and libnx) end the process through diagAbortWithResult: on a GPU
// channel error that is an svcBreak, a crash report and a console that hangs
// while it is written. Linked with --wrap (CMakeLists.txt), it lands here
// instead: the result and the last GPU commands go to the log, and rePOP
// exits the way a stall does, releasing the GPU.
// deko3d's Queue::checkError asks the GPU channel why it failed and, in a
// release build, says nothing. Wrapped (CMakeLists.txt) to log the answer:
// the notification type (31 = MMU fault, 8 = idle timeout, 32 = pushbuffer
// DMA error, 25 = illegal method) and the error's raw words (an MMU fault's
// address among them).
extern "C" Result __real_nvGpuChannelGetErrorNotification(NvGpuChannel* c, NvNotification* n);
extern "C" Result __wrap_nvGpuChannelGetErrorNotification(NvGpuChannel* c, NvNotification* n) {
    Result rc = __real_nvGpuChannelGetErrorNotification(c, n);
    // deko3d asks after every fence poll that finds the GPU still busy
    // (Fence::wait -> checkQueueErrors); the answer is then "no error" (rc
    // 0xEA01 or status 0): console run 17 logged 130 of those, each flushed
    // to the SD card from the executor. Only real errors, and the first three.
    static int quiet;
    if ((R_FAILED(rc) || !n->status) && quiet++ >= 3) return rc;
    std::fprintf(RESOT_ERR, "[deko3d] GPU error notification: rc 0x%X type %u info16 0x%X status 0x%X time %llu\n", rc,
                 R_SUCCEEDED(rc) ? n->info32 : 0, R_SUCCEEDED(rc) ? n->info16 : 0, R_SUCCEEDED(rc) ? n->status : 0,
                 R_SUCCEEDED(rc) ? (unsigned long long)n->timestamp : 0ull);
    std::fflush(RESOT_ERR);
    return rc;
}
extern "C" Result __real_nvGpuChannelGetErrorInfo(NvGpuChannel* c, NvError* e);
extern "C" Result __wrap_nvGpuChannelGetErrorInfo(NvGpuChannel* c, NvError* e) {
    Result rc = __real_nvGpuChannelGetErrorInfo(c, e);
    if (R_SUCCEEDED(rc)) {
        std::fprintf(RESOT_ERR, "[deko3d] GPU error info: type %u (1 page fault, 2 method, 3 rejected, 4 timeout); words",
                     e->type);
        for (int i = 0; i < 12; i++) std::fprintf(RESOT_ERR, " %08X", e->info[i]);
        std::fprintf(RESOT_ERR, "\n");
    } else {
        std::fprintf(RESOT_ERR, "[deko3d] GPU error info: rc 0x%X\n", rc);
    }
    std::fflush(RESOT_ERR);
    return rc;
}

// The submission itself (console runs 5 and 8: deko3d's flush aborted with
// the channel reporting no error -- the error query timed out, 0xEA01):
// the kickoff's own result and how many entries it carried.
extern "C" Result __real_nvGpuChannelKickoff(NvGpuChannel* c);
extern "C" Result __wrap_nvGpuChannelKickoff(NvGpuChannel* c) {
    uint32_t entries = c->num_entries;
    Result rc = __real_nvGpuChannelKickoff(c);
    g_stats.kickoffs++;
    g_stats.kickoff_entries += entries;
    for (uint32_t m = g_stats.kickoff_max.load(); entries > m && !g_stats.kickoff_max.compare_exchange_weak(m, entries);) {}
    if (R_FAILED(rc)) {
        std::fprintf(RESOT_ERR, "[deko3d] GPU kickoff FAILED: rc 0x%X (module %u, description %u) with %u entries\n",
                     rc, R_MODULE(rc), R_DESCRIPTION(rc), entries);
        for (uint32_t i = 0; i < entries && i < 8; i++)
            std::fprintf(RESOT_ERR, "[deko3d]   entry %u: %08X %08X\n", i, c->entries[i].desc32[0],
                         c->entries[i].desc32[1]);
        std::fflush(RESOT_ERR);
    }
    return rc;
}
extern "C" Result __real_nvGpuChannelAppendEntry(NvGpuChannel* c, iova_t start, size_t num_cmds, u32 flags,
                                                 u32 flush_threshold);
extern "C" Result __wrap_nvGpuChannelAppendEntry(NvGpuChannel* c, iova_t start, size_t num_cmds, u32 flags,
                                                 u32 flush_threshold) {
    g_ring_entries++;
    Result rc = __real_nvGpuChannelAppendEntry(c, start, num_cmds, flags, flush_threshold);
    if (R_FAILED(rc)) {
        std::fprintf(RESOT_ERR, "[deko3d] GPU entry append FAILED: rc 0x%X, %u entries queued, start 0x%llX, %zu cmds\n",
                     rc, c->num_entries, (unsigned long long)start, num_cmds);
        std::fflush(RESOT_ERR);
    }
    return rc;
}

extern "C" [[noreturn]] void __wrap_diagAbortWithResult(Result rc) {
    std::fprintf(RESOT_ERR, "[deko3d] abort with result 0x%X (module %u, description %u)%s\n", rc, R_MODULE(rc),
                 R_DESCRIPTION(rc), R_MODULE(rc) == 359 ? ": deko3d error; the GPU channel faulted" : "");
    GpuStalled("abort");
}

bool SDL_SubmitGPUCommandBuffer(SDL_GPUCommandBuffer* c) { return Submit(c, nullptr); }
SDL_GPUFence* SDL_SubmitGPUCommandBufferAndAcquireFence(SDL_GPUCommandBuffer* c) {
    SDL_GPUFence* f = nullptr;
    Submit(c, &f);
    return f;
}

bool SDL_CancelGPUCommandBuffer(SDL_GPUCommandBuffer* c) {
    if (c->present_slot >= 0) return Submit(c, nullptr);   // an acquired image must still be presented
    dkCmdBufClear(c->cb);
    std::lock_guard<std::recursive_mutex> hold(g_res_lock);
    c->open = false;
    for (auto* q : c->queries) q->pending = false;
    c->queries.clear();
    MarkDone(c->serial);
    return true;
}

bool SDL_QueryGPUFence(SDL_GPUDevice*, SDL_GPUFence* f) {
    bool done = dkFenceWait(&f->fence, 0) == DkResult_Success;
    if (done) PollFences();
    return done;
}

bool SDL_WaitForGPUFences(SDL_GPUDevice*, bool wait_all, SDL_GPUFence* const* fences, Uint32 count) {
    for (Uint32 i = 0; i < count; i++) {
        WaitFence(&fences[i]->fence, "fence wait");
        if (!wait_all) break;
    }
    PollFences();
    return true;
}

void SDL_ReleaseGPUFence(SDL_GPUDevice*, SDL_GPUFence* f) { delete f; }

bool SDL_WaitForGPUIdle(SDL_GPUDevice*) {
    QueueIdle("idle wait");
    PollFences();
    return true;
}

bool SDL_WaitAndAcquireGPUSwapchainTexture(SDL_GPUCommandBuffer* c, SDL_Window* window, SDL_GPUTexture** tex,
                                           Uint32* w, Uint32* h) {
    *tex = nullptr;
    if (!g_swapchain || resot_nx_window_epoch(window) != g_window_epoch) {
        DestroySwapchain();
        if (!CreateSwapchain(window)) return SDL_SetError("swapchain recreation failed");
    }
    // Console run 37 (heavy scene): 19 ms of GPU work a frame, yet 32 fps,
    // the executor waiting ~21 ms a frame for the previous frame's fence. The
    // acquire below is a wait in the queue for the display to give back an
    // image, and everything submitted after it waits too: the frame's
    // unsubmitted tail (here the 7.5 ms pass and the glow) started only once
    // the panel released an image at a vblank, so a frame over 16.7 ms became
    // 33.3. Only the composite that follows writes the swapchain image, so the
    // frame's own work goes to the GPU first.
    // Run 39: that reading was wrong. The GPU timestamps are ticks (x625/384
    // to ns, see PollFences): run 37's "19.2 ms" was 31 ms of GPU work, so
    // 32 fps was the GPU's own limit, and the span (which contains the
    // acquire) equals the busy time -- the acquire never stalled. Off by
    // default again; RESOT_EARLY_SUBMIT=1 still does it.
    {
        static int early = -1;
        if (early < 0) { const char* e = std::getenv("RESOT_EARLY_SUBMIT"); early = e && std::atoi(e) != 0; }
        if (early && c->splits) { SplitList(c, 1); g_stats.early_submits++; }
    }
    {
        std::lock_guard<std::mutex> hold(g_queue_lock);
        uint64_t t0 = armGetSystemTick();
        c->present_slot = dkQueueAcquireImage(g_queue, g_swapchain);
        g_stats.wait_acquire_ns += armTicksToNs(armGetSystemTick() - t0);
    }
    if (c->present_slot < 0) return true;   // nothing this time, as SDL allows
    *tex = &g_swap_tex[c->present_slot];
    if (w) *w = (*tex)->w;
    if (h) *h = (*tex)->h;
    return true;
}

// ── uniforms ──

static void PushUniform(SDL_GPUCommandBuffer* c, DkStage stage, Uint32 slot, const void* data, Uint32 length) {
    if (!length || slot >= DK_NUM_UNIFORM_BUFS) return;
    if (length > DK_UNIFORM_BUF_MAX_SIZE) length = DK_UNIFORM_BUF_MAX_SIZE;   // the hardware's limit
    Trace("uniform", stage, slot, length);
    g_stats.uniform_binds++;
    c->splits++;
    Alloc a = UniformSpace(c, length);
    std::memcpy(a.cpu(), data, length);
    dkCmdBufBindUniformBuffer(c->cb, stage, slot, a.gpu(), Align(length, 16));
    int si = stage == DkStage_Fragment ? 1 : 0;
    c->ubo_addr[si][slot] = a.gpu();
    c->ubo_size[si][slot] = Align(length, 16);
    c->ubo_valid[si] |= 1u << slot;
}
void SDL_PushGPUVertexUniformData(SDL_GPUCommandBuffer* c, Uint32 slot, const void* data, Uint32 length) {
    PushUniform(c, DkStage_Vertex, slot, data, length);
}
void SDL_PushGPUFragmentUniformData(SDL_GPUCommandBuffer* c, Uint32 slot, const void* data, Uint32 length) {
    PushUniform(c, DkStage_Fragment, slot, data, length);
}

// ── render passes ──

SDL_GPURenderPass* SDL_BeginGPURenderPass(SDL_GPUCommandBuffer* c, const SDL_GPUColorTargetInfo* colors,
                                          Uint32 num_colors, const SDL_GPUDepthStencilTargetInfo* depth) {
    SplitList(c);   // only between passes: split inside one, the 3D menu came out solid red
    ClearNewTargets(c);
    // A fragment barrier at every pass start (58 a frame in console run 19's
    // heaviest scene, where the executor waited ~13 ms a frame for the GPU)
    // is needed only when this pass writes a texture that draws since the
    // last barrier sampled (they may still be reading it). A pass that samples
    // what an earlier one drew gets its barrier when it binds that texture
    // (SDL_BindGPUFragmentSamplers). RESOT_PASS_BARRIERS=1: one at every pass.
    {
        static int every = -1;
        if (every < 0) every = std::getenv("RESOT_PASS_BARRIERS") != nullptr;
        bool need = every != 0;
        for (Uint32 i = 0; i < num_colors && i < DK_MAX_RENDER_TARGETS && !need; i++)
            if (colors[i].texture && colors[i].texture->s_epoch == g_barrier_epoch) need = true;
        if (depth && depth->texture && depth->texture->s_epoch == g_barrier_epoch) need = true;
        Hazards(c, need ? DkBarrier_Fragments : DkBarrier_None, need ? DkInvalidateFlags_Image : 0);
        for (Uint32 i = 0; i < num_colors && i < DK_MAX_RENDER_TARGETS; i++)
            if (colors[i].texture) colors[i].texture->w_epoch = g_barrier_epoch;
        if (depth && depth->texture) depth->texture->w_epoch = g_barrier_epoch;
    }
    DkImageView views[DK_MAX_RENDER_TARGETS], dview;
    const DkImageView* ptrs[DK_MAX_RENDER_TARGETS];
    num_colors = std::min<Uint32>(num_colors, DK_MAX_RENDER_TARGETS);
    // The render area is the smallest of the targets: the hardware does not
    // keep a draw inside each surface, so a depth buffer smaller than the
    // colour target (or the reverse) is written past its end -- a GPU page
    // fault on the console, silently ignored by Ryujinx.
    uint32_t w = ~0u, h = ~0u;
    if (c->pass_time && c->pass_n < SDL_GPUCommandBuffer::kPassTimes) {
        uint32_t n = c->pass_n++;
        dkCmdBufReportCounter(c->cb, DkCounter_Timestamp, c->pass_time.gpu() + n * 32);
        c->pass_open = int(n);
        c->pass_w[n] = num_colors && colors[0].texture ? colors[0].texture->w : (depth ? depth->texture->w : 0);
        c->pass_h[n] = num_colors && colors[0].texture ? colors[0].texture->h : (depth ? depth->texture->h : 0);
        c->pass_draws0[n] = c->draw_count; c->pass_idx0[n] = c->index_count;
        c->pass_fs[n] = c->pass_fsg[n] = c->pass_an[n] = 0;
        c->pass_tex[n][0] = c->pass_tex[n][1] = c->pass_tex[n][2] = c->pass_tex[n][3] = 0;
    }
    for (Uint32 i = 0; i < num_colors; i++) {
        const SDL_GPUTexture* t = colors[i].texture;
        uint32_t mip = std::min<uint32_t>(colors[i].mip_level, t->levels - 1);
        uint32_t layer = std::min<uint32_t>(colors[i].layer_or_depth_plane, t->layers - 1);
        if (mip != colors[i].mip_level || layer != colors[i].layer_or_depth_plane) {
            static int told;
            if (told++ < 10) Log("render target mip %u layer %u outside %ux%u (%u levels, %u layers); clamped",
                                 colors[i].mip_level, colors[i].layer_or_depth_plane, t->w, t->h, t->levels, t->layers);
        }
        View(t, views[i], mip, layer, t->cube || mip);
        ptrs[i] = &views[i];
        w = std::min(w, std::max(1u, t->w >> mip));
        h = std::min(h, std::max(1u, t->h >> mip));
    }
    if (depth) {
        View(depth->texture, dview, 0, 0, false);
        if (num_colors && (depth->texture->w < w || depth->texture->h < h)) {
            static int told;
            if (told++ < 10) Log("depth target %ux%u smaller than colour %ux%u; render area clipped",
                                 depth->texture->w, depth->texture->h, w, h);
        }
        w = std::min(w, depth->texture->w);
        h = std::min(h, depth->texture->h);
    }
    if (w == ~0u) w = h = 1;
    g_stats.passes++;
    Trace("pass", num_colors | (depth ? 0x100u : 0u), w | (h << 16),
          // (swapchain images have no block of their own: 0)
          num_colors && colors[0].texture->mem ? uint32_t(colors[0].texture->mem.gpu() >> 8) : 0u,
          depth && depth->texture->mem ? uint32_t(depth->texture->mem.gpu() >> 8) : 0u);
    dkCmdBufBindRenderTargets(c->cb, ptrs, num_colors, depth ? &dview : nullptr);
    c->target_w = w;
    c->target_h = h;
    DkViewport vp = {0, 0, float(w), float(h), 0.0f, 1.0f};
    DkScissor sc = {0, 0, w, h};
    dkCmdBufSetViewports(c->cb, 0, &vp, 1);
    dkCmdBufSetScissors(c->cb, 0, &sc, 1);
    c->viewport = vp; c->scissor = sc;
    c->viewport_set = c->scissor_set = true;
    c->blend_set = false;
    for (Uint32 i = 0; i < num_colors; i++)
        if (colors[i].load_op == SDL_GPU_LOADOP_CLEAR)
            dkCmdBufClearColorFloat(c->cb, i, DkColorMask_RGBA, colors[i].clear_color.r, colors[i].clear_color.g,
                                    colors[i].clear_color.b, colors[i].clear_color.a);
    if (depth) {
        bool clear_depth = depth->load_op == SDL_GPU_LOADOP_CLEAR;
        bool clear_stencil = HasStencil(depth->texture->format) && depth->stencil_load_op == SDL_GPU_LOADOP_CLEAR;
        if (clear_depth || clear_stencil)
            dkCmdBufClearDepthStencil(c->cb, clear_depth, depth->clear_depth, clear_stencil ? 0xFF : 0,
                                      depth->clear_stencil);
    }
    c->pipeline = nullptr;
    return &c->render_pass;
}

void SDL_EndGPURenderPass(SDL_GPURenderPass* pass) {
    SDL_GPUCommandBuffer* c = pass->cmd;
    c->pipeline = nullptr;
    // The pass's end (written by the ROP once its fragments are done): pass
    // times without the gaps between passes, where the GPU waited for the
    // executor's next piece or for a swapchain image.
    if (c->pass_time && c->pass_open >= 0) {
        dkCmdBufReportCounter(c->cb, DkCounter_Timestamp, c->pass_time.gpu() + uint32_t(c->pass_open) * 32 + 16);
        c->pass_open = -1;
    }
}

void SDL_BindGPUGraphicsPipeline(SDL_GPURenderPass* pass, SDL_GPUGraphicsPipeline* p) {
    SDL_GPUCommandBuffer* c = pass->cmd;
    Hazards(c, DkBarrier_None, 0);
    c->splits++;
    const DkShader* shaders[2] = {&p->vs, &p->fs};
    dkCmdBufBindShaders(c->cb, DkStageFlag_GraphicsMask, shaders, 2);
    if (c->pass_n && c->pass_n <= SDL_GPUCommandBuffer::kPassTimes && p->fs_sz > c->pass_fs[c->pass_n - 1]) {
        c->pass_fs[c->pass_n - 1] = p->fs_sz;
        c->pass_fsg[c->pass_n - 1] = p->fs_gprs;
    }
    dkCmdBufBindRasterizerState(c->cb, &p->rs);
    dkCmdBufBindColorState(c->cb, &p->cs);
    dkCmdBufBindColorWriteState(c->cb, &p->cws);
    dkCmdBufBindBlendStates(c->cb, 0, &p->bs, 1);
    dkCmdBufBindDepthStencilState(c->cb, &p->ds);
    if (p->ds.stencilTestEnable)
        dkCmdBufSetStencil(c->cb, DkFace_FrontAndBack, p->stencil_write_mask, c->stencil_ref, p->stencil_compare_mask);
    if (p->depth_bias) dkCmdBufSetDepthBias(c->cb, p->bias_constant, p->bias_clamp, p->bias_slope);
    // Bound even when empty: a pipeline without vertex inputs (the screen
    // blits) otherwise kept the previous pipeline's eight attributes enabled.
    dkCmdBufBindVtxAttribState(c->cb, p->num_attribs ? p->attribs : nullptr, p->num_attribs);
    dkCmdBufBindVtxBufferState(c->cb, p->num_buffers ? p->buffers : nullptr, p->num_buffers);
    c->pipeline = p;
    Trace("pipeline", p->num_attribs, p->num_buffers, p->fs_cube_slots, p->fs_flat_slots);
}

void SDL_SetGPUViewport(SDL_GPURenderPass* pass, const SDL_GPUViewport* v) {
    DkViewport vp = {v->x, v->y, v->w, v->h, v->min_depth, v->max_depth};
    dkCmdBufSetViewports(pass->cmd->cb, 0, &vp, 1);
    pass->cmd->viewport = vp;
    pass->cmd->viewport_set = true;
}

void SDL_SetGPUScissor(SDL_GPURenderPass* pass, const SDL_Rect* r) {
    int x = std::max(0, r->x), y = std::max(0, r->y);
    int w = std::max(0, r->w - (x - r->x)), h = std::max(0, r->h - (y - r->y));
    const SDL_GPUCommandBuffer* c = pass->cmd;   // never past the render area
    if (c->target_w) {
        x = std::min<int>(x, int(c->target_w)); y = std::min<int>(y, int(c->target_h));
        w = std::min<int>(w, int(c->target_w) - x); h = std::min<int>(h, int(c->target_h) - y);
    }
    DkScissor sc = {uint32_t(x), uint32_t(y), uint32_t(w), uint32_t(h)};
    dkCmdBufSetScissors(pass->cmd->cb, 0, &sc, 1);
    pass->cmd->scissor = sc;
    pass->cmd->scissor_set = true;
}

void SDL_SetGPUBlendConstants(SDL_GPURenderPass* pass, SDL_FColor c) {
    dkCmdBufSetBlendConst(pass->cmd->cb, c.r, c.g, c.b, c.a);
    pass->cmd->blend[0] = c.r; pass->cmd->blend[1] = c.g; pass->cmd->blend[2] = c.b; pass->cmd->blend[3] = c.a;
    pass->cmd->blend_set = true;
}

void SDL_SetGPUStencilReference(SDL_GPURenderPass* pass, Uint8 ref) {
    SDL_GPUCommandBuffer* c = pass->cmd;
    c->stencil_ref = ref;
    if (c->pipeline && c->pipeline->ds.stencilTestEnable)
        dkCmdBufSetStencil(c->cb, DkFace_FrontAndBack, c->pipeline->stencil_write_mask, ref,
                           c->pipeline->stencil_compare_mask);
}

void SDL_BindGPUVertexBuffers(SDL_GPURenderPass* pass, Uint32 first, const SDL_GPUBufferBinding* b, Uint32 n) {
    for (Uint32 i = 0; i < n; i++) {
        const SDL_GPUBuffer* buf = b[i].buffer;
        if (!buf || b[i].offset >= buf->size) continue;   // size - offset would wrap: a huge range
        Trace("vertexbuf", first + i, b[i].offset, buf->size);
        dkCmdBufBindVtxBuffer(pass->cmd->cb, first + i, buf->mem.gpu() + b[i].offset, buf->size - b[i].offset);
    }
}

void SDL_BindGPUIndexBuffer(SDL_GPURenderPass* pass, const SDL_GPUBufferBinding* b, SDL_GPUIndexElementSize size) {
    SDL_GPUCommandBuffer* c = pass->cmd;
    if (!b->buffer || b->offset >= b->buffer->size) { c->ib_avail = 0; return; }
    c->ib_avail = b->buffer->size - b->offset;
    c->ib_isize = size == SDL_GPU_INDEXELEMENTSIZE_32BIT ? 4 : 2;
    Trace("indexbuf", b->offset, b->buffer->size, c->ib_isize);
    dkCmdBufBindIdxBuffer(pass->cmd->cb, size == SDL_GPU_INDEXELEMENTSIZE_32BIT ? DkIdxFormat_Uint32 : DkIdxFormat_Uint16,
                          b->buffer->mem.gpu() + b->offset);
}

void SDL_BindGPUFragmentSamplers(SDL_GPURenderPass* pass, Uint32 first, const SDL_GPUTextureSamplerBinding* b,
                                 Uint32 n) {
    DkResHandle handles[DK_NUM_TEXTURE_BINDINGS];
    n = std::min<Uint32>(n, DK_NUM_TEXTURE_BINDINGS);
    // A texture a render pass wrote since the last barrier: finish that
    // drawing and drop stale texture-cache lines before this draw reads it.
    for (Uint32 i = 0; i < n; i++)
        if (b[i].texture && b[i].texture->w_epoch == g_barrier_epoch) {
            GpuBarrier(pass->cmd, DkBarrier_Fragments, DkInvalidateFlags_Image);
            break;
        }
    for (Uint32 i = 0; i < n; i++)
        if (b[i].texture) const_cast<SDL_GPUTexture*>(b[i].texture)->s_epoch = g_barrier_epoch;
    if (SDL_GPUCommandBuffer* c = pass->cmd; c->pass_n && c->pass_n <= SDL_GPUCommandBuffer::kPassTimes) {
        uint32_t k = c->pass_n - 1;
        for (Uint32 i = 0; i < n; i++) {
            const SDL_GPUTexture* t = b[i].texture;
            if (!t) continue;
            if (uint64_t(t->w) * t->h > uint64_t(c->pass_tex[k][0]) * c->pass_tex[k][1]) {
                c->pass_tex[k][0] = t->w; c->pass_tex[k][1] = t->h;
                c->pass_tex[k][2] = t->levels; c->pass_tex[k][3] = uint32_t(t->dk_format);
            }
            if (b[i].sampler) c->pass_an[k] = std::max<uint32_t>(c->pass_an[k], b[i].sampler->aniso * 2u + b[i].sampler->lin);
        }
    }
    for (Uint32 i = 0; i < n; i++) {
        // A texture made without SAMPLER usage, or a missing binding, has no
        // descriptor (-1, which deko3d would take as image 0xFFFFF: a read
        // past the table, a GPU fault). Bind the dummy instead.
        int img = b[i].texture && b[i].texture->desc >= 0 ? b[i].texture->desc : g_dummy_image;
        int smp = b[i].sampler && b[i].sampler->desc >= 0 ? b[i].sampler->desc : g_dummy_sampler;
        if (img < 0 || smp < 0) { static int told; if (!told++) Log("sampler binding without a descriptor; skipped"); return; }
        handles[i] = dkMakeTextureHandle(uint32_t(img), uint32_t(smp));
        uint32_t slot = (first + i) & 31, bit = 1u << slot;
        pass->cmd->tex_want[slot] = handles[i];
        pass->cmd->tex_known |= bit;
        if (b[i].texture && b[i].texture->desc >= 0 && b[i].texture->cube) pass->cmd->tex_cube |= bit;
        else pass->cmd->tex_cube &= ~bit;
    }
    // Bound at the next draw (BindTexturesForDraw): every dkCmdBufBindTextures
    // ends a GPU command entry, and one frame of separate binds (plus stand-ins
    // slot by slot) reached 766 entries, more than the GPU's command ring could
    // take with two frames queued -- the console's "kickoff FAILED: timeout".
    Hazards(pass->cmd, DkBarrier_None, 0);
    Trace("textures", first, n, n ? uint32_t(handles[0]) : 0u, n > 1 ? uint32_t(handles[1]) : 0u);
}

// RESOT_SPLIT_TEST=1: split inside render passes every few draws, to check
// that SplitList re-applies everything the next draws rely on. Test only.
static void SplitTest(SDL_GPUCommandBuffer* c) {
    static int on = -1;
    if (on < 0) on = std::getenv("RESOT_SPLIT_TEST") != nullptr;
    if (!on || c->splits < 8) return;
    SDL_GPUGraphicsPipeline* p = c->pipeline;
    SplitList(c, 8);
    if (p) SDL_BindGPUGraphicsPipeline(&c->render_pass, p);   // as the renderer would after a split
}

// The textures the current pipeline samples, bound in one call when they
// differ from what is bound. A texture of the wrong kind for the shader's
// sampler (a 2D image read as a cube map reads six faces' worth of memory past
// the image) or a slot never bound gets the matching stand-in.
static void BindTexturesForDraw(SDL_GPUCommandBuffer* c) {
    const SDL_GPUGraphicsPipeline* p = c->pipeline;
    uint32_t want_cube = p->fs_cube_slots, want_flat = p->fs_flat_slots, used = want_cube | want_flat;
    if (!used || g_dummy_sampler < 0) return;
    DkResHandle desired[32];
    uint32_t lo = 32, hi = 0;
    for (uint32_t slot = 0; slot < 32 && slot < DK_NUM_TEXTURE_BINDINGS; slot++) {
        uint32_t bit = 1u << slot;
        if (!(used & bit)) continue;
        bool cube = want_cube & bit;
        bool ok = (c->tex_known & bit) && (cube == bool(c->tex_cube & bit));
        int dummy = cube ? g_dummy_cube : g_dummy_image;
        if (!ok && dummy >= 0) {
            static int told;
            if (told++ < 20)
                Log("fragment texture slot %u: shader samples a %s, bound is %s; stand-in bound", slot,
                    cube ? "cube map" : "2D texture",
                    !(c->tex_known & bit) ? "nothing" : (c->tex_cube & bit) ? "a cube map" : "2D");
        }
        desired[slot] = ok || dummy < 0 ? c->tex_want[slot] : dkMakeTextureHandle(uint32_t(dummy), uint32_t(g_dummy_sampler));
        if (!(c->tex_gpu_valid & bit) || c->tex_gpu[slot] != desired[slot]) {
            lo = std::min(lo, slot);
            hi = std::max(hi, slot);
        }
    }
    if (lo > hi) return;
    // Slots inside the range the pipeline does not sample keep what they hold.
    for (uint32_t slot = lo; slot <= hi; slot++) {
        uint32_t bit = 1u << slot;
        if (used & bit) continue;
        desired[slot] = (c->tex_gpu_valid & bit) ? c->tex_gpu[slot]
                      : (c->tex_known & bit)     ? c->tex_want[slot]
                      : dkMakeTextureHandle(uint32_t(g_dummy_image), uint32_t(g_dummy_sampler));
    }
    c->splits++;
    dkCmdBufBindTextures(c->cb, DkStage_Fragment, lo, desired + lo, hi - lo + 1);
    for (uint32_t slot = lo; slot <= hi; slot++) { c->tex_gpu[slot] = desired[slot]; c->tex_gpu_valid |= 1u << slot; }
    g_stats.texture_binds++;
}

void SDL_DrawGPUPrimitives(SDL_GPURenderPass* pass, Uint32 vertices, Uint32 instances, Uint32 first_vertex,
                           Uint32 first_instance) {
    SDL_GPUCommandBuffer* c = pass->cmd;
    if (!c->pipeline) return;
    SplitTest(c);
    BindTexturesForDraw(c);
    g_stats.draws++;
    c->draw_count++; c->index_count += vertices;
    Trace("draw", vertices, instances, first_vertex);
    dkCmdBufDraw(c->cb, c->pipeline->prim, vertices, instances, first_vertex, first_instance);
}

void SDL_DrawGPUIndexedPrimitives(SDL_GPURenderPass* pass, Uint32 indices, Uint32 instances, Uint32 first_index,
                                  Sint32 vertex_offset, Uint32 first_instance) {
    SDL_GPUCommandBuffer* c = pass->cmd;
    if (!c->pipeline) return;
    // deko3d's index buffer has no size: indices past its end are fetched
    // from whatever follows (a page fault on the console).
    if ((uint64_t(first_index) + indices) * c->ib_isize > c->ib_avail) {
        static int told;
        if (told++ < 20) Log("indexed draw of %u indices from %u reads past the index buffer (%llu bytes); skipped",
                             indices, first_index, (unsigned long long)c->ib_avail);
        return;
    }
    SplitTest(c);
    BindTexturesForDraw(c);
    g_stats.draws++;
    c->draw_count++; c->index_count += indices;
    Trace("drawindexed", indices, first_index, uint32_t(vertex_offset), instances);
    dkCmdBufDrawIndexed(c->cb, c->pipeline->prim, indices, instances, first_index, vertex_offset, first_instance);
}

// ── copies ──

SDL_GPUCopyPass* SDL_BeginGPUCopyPass(SDL_GPUCommandBuffer* c) {
    SplitList(c);
    ClearNewTargets(c);
    g_stats.copy_passes++;
    // What was drawn before may read what this pass writes.
    Hazards(c, DkBarrier_Full, 0);
    return &c->copy_pass;
}

void SDL_EndGPUCopyPass(SDL_GPUCopyPass* pass) {
    // Every engine done with the copies, and the texture and constant caches
    // dropped: the renderer rewrites the same vertex/index ring and texture
    // memory frame after frame. Not the L2: every GPU engine reads and writes
    // through that one cache, so copies and draws already agree there; only
    // memory the CPU wrote needs it, and that is dropped once per command
    // buffer (SDL_AcquireGPUCommandBuffer). On the Tegra an L2 flush per copy
    // pass is a full write-back and refill -- free in Ryujinx, not on the console.
    GpuBarrier(pass->cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Shader);
}

// A backing becomes busy the moment a copy from it is recorded, not at Submit:
// the renderer maps the same transfer buffer again (cycle=true) for the next
// texture or vertex batch while this command buffer is still being recorded.
// Stamped only at Submit, the backing looked free, Map handed it back, and the
// next batch overwrote data whose copy had not run yet -- textures and
// vertices of one draw showing another's (red surfaces, garbage menu quads).
static SDL_GPUTransferBuffer::Backing& Using(SDL_GPUCommandBuffer* c, SDL_GPUTransferBuffer* t) {
    auto& b = t->backings[t->current];
    b.last_use = c->serial;
    c->transfers.push_back(&b);
    return b;
}

// SDL lets the caller map a transfer buffer again (cycle=true) for the next
// upload while this command buffer is still being recorded. Giving each map a
// whole new backing, as SDL's own drivers do, costs the buffer's full size per
// upload and holds it until the frame is done: the game uploads hundreds of
// textures in one frame while loading, through a buffer sized for the largest,
// and the transfer heap reached 860 MB on the console (the system crawled at
// 2-3 fps, HOME menu included). Instead each upload's exact bytes are copied,
// when recorded, into this command buffer's staging chunks; past
// kStageFlushBytes in one command buffer, the work so far is submitted and
// waited for, and the staging reused.
// A copy region inside its image: the copy engine writes wherever the region
// says, and past an image's end is another resource or unmapped memory.
static bool RegionFits(const SDL_GPUTexture* t, uint32_t mip, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                       uint32_t h, const char* what) {
    bool ok = t && mip < t->levels && layer < t->layers;
    if (ok) {
        uint32_t mw = std::max(1u, t->w >> mip), mh = std::max(1u, t->h >> mip);
        ok = uint64_t(x) + w <= mw && uint64_t(y) + h <= mh;
    }
    if (!ok) {
        static int told;
        if (told++ < 20)
            Log("%s region %ux%u+%u+%u (mip %u layer %u) outside %ux%u (%u levels, %u layers); skipped", what, w, h, x,
                y, mip, layer, t ? t->w : 0, t ? t->h : 0, t ? t->levels : 0, t ? t->layers : 0);
    }
    return ok;
}

constexpr uint32_t kStageChunk = 4u << 20;
constexpr uint64_t kStageFlushBytes = 16u << 20;

static void FlushMidway(SDL_GPUCommandBuffer* c) {
    Trace("flushmidway", uint32_t(c->staging_total >> 10));
    DkCmdList list = dkCmdBufFinishList(c->cb);
    DkFence f;
    {
        std::lock_guard<std::mutex> hold(g_queue_lock);
        dkQueueSubmitCommands(g_queue, list);
        dkQueueSignalFence(g_queue, &f, true);
        dkQueueFlush(g_queue);
    }
    WaitFence(&f, "upload staging flush");
    c->splits = 0;
    c->pieces = 0;   // the idle wait covered them
    // The staging is refilled from its start: the copies that read it next
    // must not see the GPU's cached copy of what was there.
    GpuBarrier(c, DkBarrier_None, DkInvalidateFlags_L2Cache);
    c->staging_chunk = 0;
    c->staging_used = 0;
    c->staging_total = 0;
}

static DkGpuAddr Stage(SDL_GPUCommandBuffer* c, const uint8_t* data, uint32_t bytes) {
    uint32_t need = Align(bytes, 256);
    if (c->staging_total && c->staging_total + need > kStageFlushBytes) FlushMidway(c);
    while (c->staging_chunk < c->staging.size() &&
           c->staging_used + need > c->staging[c->staging_chunk].size) {
        if (c->staging_used == 0 && need > c->staging[c->staging_chunk].size) break;   // too small even empty
        c->staging_chunk++;
        c->staging_used = 0;
    }
    if (c->staging_chunk >= c->staging.size() || need > c->staging[c->staging_chunk].size) {
        Alloc a = HeapTake(kHeapTransfer, std::max(kStageChunk, need), 256);
        if (!a) { GpuStalled("out of upload staging memory"); }
        c->staging.insert(c->staging.begin() + long(c->staging_chunk), a);
        c->staging_used = 0;
    }
    const Alloc& a = c->staging[c->staging_chunk];
    uint8_t* dst = a.cpu() + c->staging_used;
    std::memcpy(dst, data, bytes);
    armDCacheFlush(dst, bytes);
    DkGpuAddr gpu = a.gpu() + c->staging_used;
    c->staging_used += need;
    c->staging_total += need;
    g_stats.upload_kb += need >> 10;
    return gpu;
}

void SDL_UploadToGPUBuffer(SDL_GPUCopyPass* pass, const SDL_GPUTransferBufferLocation* src,
                           const SDL_GPUBufferRegion* dst, bool) {
    const SDL_GPUTransferBuffer* t = src->transfer_buffer;
    if (!dst->size || src->offset >= t->size || dst->offset >= dst->buffer->size) return;
    uint32_t bytes = std::min<uint32_t>(std::min<uint32_t>(dst->size, t->size - src->offset),
                                        dst->buffer->size - dst->offset);
    Trace("uploadbuf", dst->offset, bytes, dst->buffer->size);
    DkGpuAddr from = Stage(pass->cmd, t->backings[t->current].mem.cpu() + src->offset, bytes);
    dkCmdBufCopyBuffer(pass->cmd->cb, from, dst->buffer->mem.gpu() + dst->offset, bytes);
}

// RE-SoT (Switch): an upload from the caller's own memory. Stage copies the
// bytes when recorded, as for a transfer buffer, so the renderer's queue need
// not be copied into one first (68 MB per 5 s in the big hall, run 176).
extern "C" void RESOT_UploadHostToGPUBuffer(SDL_GPUCopyPass* pass, const void* data, const SDL_GPUBufferRegion* dst) {
    if (!dst->size || dst->offset >= dst->buffer->size) return;
    uint32_t bytes = std::min<uint32_t>(dst->size, dst->buffer->size - dst->offset);
    Trace("uploadhost", dst->offset, bytes, dst->buffer->size);
    DkGpuAddr from = Stage(pass->cmd, static_cast<const uint8_t*>(data), bytes);
    dkCmdBufCopyBuffer(pass->cmd->cb, from, dst->buffer->mem.gpu() + dst->offset, bytes);
}

void SDL_UploadToGPUTexture(SDL_GPUCopyPass* pass, const SDL_GPUTextureTransferInfo* src,
                            const SDL_GPUTextureRegion* dst, bool) {
    const SDL_GPUTransferBuffer* tb = src->transfer_buffer;
    const SDL_GPUTexture* t = dst->texture;
    uint32_t bpp = BytesPerPixel(t->format);
    uint32_t pitch = (src->pixels_per_row ? src->pixels_per_row : dst->w) * bpp;
    uint32_t rows = src->rows_per_layer ? src->rows_per_layer : dst->h;
    if (!dst->w || !dst->h || src->offset >= tb->size) return;
    if (!RegionFits(t, dst->mip_level, dst->layer, dst->x, dst->y, dst->w, dst->h, "upload")) return;
    Trace("uploadtex", dst->w, dst->h, dst->mip_level | (dst->layer << 8), t->w);
    uint32_t bytes = std::min<uint32_t>(pitch * (dst->h - 1) + dst->w * bpp, tb->size - src->offset);
    if (uint32_t bb = BlockBytes(t->format)) {
        // deko3d (dk_image.cpp dkCmdBufCopyBufferToImage): the rect in pixels,
        // rowLength in bytes per row of 4x4 blocks
        pitch = ((src->pixels_per_row ? src->pixels_per_row : dst->w) + 3) / 4 * bb;
        rows = (dst->h + 3) / 4;
        bytes = std::min<uint32_t>(pitch * rows, tb->size - src->offset);
    }
    DkImageView v;
    View(t, v, dst->mip_level, dst->layer, true);
    DkCopyBuf from = {Stage(pass->cmd, tb->backings[tb->current].mem.cpu() + src->offset, bytes), pitch, rows};
    DkImageRect rect = {dst->x, dst->y, 0, dst->w, dst->h, 1};
    dkCmdBufCopyBufferToImage(pass->cmd->cb, &from, &v, &rect, 0);
}

void SDL_DownloadFromGPUTexture(SDL_GPUCopyPass* pass, const SDL_GPUTextureRegion* src,
                                const SDL_GPUTextureTransferInfo* dst) {
    if (!RegionFits(src->texture, src->mip_level, src->layer, src->x, src->y, src->w, src->h, "download")) return;
    Trace("downloadtex", src->w, src->h, src->mip_level);
    auto& b = Using(pass->cmd, dst->transfer_buffer);
    const SDL_GPUTexture* t = src->texture;
    uint32_t bpp = BytesPerPixel(t->format);
    DkImageView v;
    View(t, v, src->mip_level, src->layer, true);
    DkImageRect rect = {src->x, src->y, 0, src->w, src->h, 1};
    DkCopyBuf to = {b.mem.gpu() + dst->offset, (dst->pixels_per_row ? dst->pixels_per_row : src->w) * bpp,
                    dst->rows_per_layer ? dst->rows_per_layer : src->h};
    dkCmdBufCopyImageToBuffer(pass->cmd->cb, &v, &rect, &to, 0);
}

void SDL_CopyGPUTextureToTexture(SDL_GPUCopyPass* pass, const SDL_GPUTextureLocation* src,
                                 const SDL_GPUTextureLocation* dst, Uint32 w, Uint32 h, Uint32 d, bool) {
    if (!RegionFits(src->texture, src->mip_level, src->layer, src->x, src->y, w, h, "copy source") ||
        !RegionFits(dst->texture, dst->mip_level, dst->layer, dst->x, dst->y, w, h, "copy destination")) return;
    Trace("copytex", w, h, src->texture->w, dst->texture->w);
    DkImageView sv, dv;
    View(src->texture, sv, src->mip_level, src->layer, true);
    View(dst->texture, dv, dst->mip_level, dst->layer, true);
    DkImageRect sr = {src->x, src->y, 0, w, h, std::max<Uint32>(d, 1)};
    DkImageRect dr = {dst->x, dst->y, 0, w, h, std::max<Uint32>(d, 1)};
    if (src->texture->dk_format == dst->texture->dk_format)
        dkCmdBufCopyImage(pass->cmd->cb, &sv, &sr, &dv, &dr, 0);
    else   // BGRA <-> RGBA (the swapchain): the 2D engine converts
        dkCmdBufBlitImage(pass->cmd->cb, &sv, &sr, &dv, &dr, DkBlitFlag_FilterNearest, 0);
}

void SDL_GenerateMipmapsForGPUTexture(SDL_GPUCommandBuffer* c, SDL_GPUTexture* t) {
    if (t->levels < 2 || IsDepth(t->format)) return;
    GpuBarrier(c, DkBarrier_Full, 0);
    for (uint32_t layer = 0; layer < t->layers; layer++)
        for (uint32_t level = 1; level < t->levels; level++) {
            DkImageView sv, dv;
            View(t, sv, level - 1, layer, true);
            View(t, dv, level, layer, true);
            uint32_t sw = std::max(1u, t->w >> (level - 1)), sh = std::max(1u, t->h >> (level - 1));
            uint32_t dw = std::max(1u, t->w >> level), dh = std::max(1u, t->h >> level);
            DkImageRect sr = {0, 0, 0, sw, sh, 1}, dr = {0, 0, 0, dw, dh, 1};
            SplitList(c);
            c->splits++;
            dkCmdBufBlitImage(c->cb, &sv, &sr, &dv, &dr, DkBlitFlag_FilterLinear, 0);
            GpuBarrier(c, DkBarrier_Full, 0);
        }
    GpuBarrier(c, DkBarrier_Full, DkInvalidateFlags_Image);
}

}  // extern "C"
