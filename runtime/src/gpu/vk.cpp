// Vulkan device, memory, batches, recorder thread and swapchain. See vk.h for the threading rules.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../display_sync.h"
#include <windows.h>
#ifdef _WIN32
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include "vk.h"
#include "hdr.h"
#include "../gcm.h"
#include "../runtime.h"
#include "../port_settings.h"
#include "counter.h"
#include "pipeline.h"
#include "watch.h"
#include <algorithm>
#include <array>
#include <map>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#ifndef _WIN32
#include "sdl_start.h"
#include <SDL3/SDL_vulkan.h>
#endif

#include "../k3vr.inl"
bool pace_on(); u64 pace_due(u64 world, u64 ready); void pace_note(u32 what, u64 value); /* pacing.cpp */ u32 cpu_count();
namespace rsx {
static const bool slow_on = getenv("KZ_TIMELINE_SLOW") != nullptr; Slow::Slow(const char* w, u32 k) : what(w), n(k), t0(slow_on ? gcm_time_ns() : 0) {} Slow::~Slow() { if (slow_on) if (const u64 d = gcm_time_ns() - t0; d > 1500000) { timeline(what, n, (u32)d); kz_log("slow step: %s (%u) %.1f ms", what, n, d / 1e6); } }
Device vk; std::atomic<u32> vk_errors{ 0 }; Batch* cur; Buffer ring, vmem; VkDeviceSize vmem_ring_base;
VkDescriptorSetLayout set_state, set_tex, set_capture; VkPipelineLayout pipe_layout; VkDescriptorSet state_set; u64 stat_waits, stat_wait_us;
static VkDebugUtilsMessengerEXT messenger;

static constexpr u32 RING_SIZE = 192u << 20, VRING_SIZE = 64u << 20, MIRROR_SIZE = 256u << 20, UBO_SLACK = 65536, BATCHES = 32;

// ---- memory: blocks per memory type, first fit. Images and buffers never share a block (bufferImageGranularity).
struct MemBlock { VkDeviceMemory m; u32 type; bool image; u8* map; VkDeviceSize size; std::map<VkDeviceSize, VkDeviceSize> free; };
static std::vector<MemBlock*> blocks; static std::mutex mem_mutex;
static Mem mem_take(const VkMemoryRequirements& r, VkMemoryPropertyFlags want, VkMemoryPropertyFlags prefer, bool image) {
    std::lock_guard g(mem_mutex); u32 type = ~0u;
    for (int pass = 0; pass < 2 && type == ~0u; pass++) for (u32 i = 0; i < vk.mem.memoryTypeCount; i++) {
        auto f = vk.mem.memoryTypes[i].propertyFlags, need = pass ? want : want | prefer; if (r.memoryTypeBits >> i & 1 && (f & need) == need) { type = i; break; } }
    if (type == ~0u) kz_fatal(nullptr, "vulkan: no memory type with properties %X", want);
    auto fit = [&](MemBlock* b) -> Mem {
        for (auto [o, s] : b->free) {
            VkDeviceSize a = (o + r.alignment - 1) / r.alignment * r.alignment; if (a + r.size > o + s) continue;
            b->free.erase(o); if (a > o) b->free[o] = a - o; if (a + r.size < o + s) b->free[a + r.size] = o + s - a - r.size;
            return { b->m, a, r.size, b->map ? b->map + a : nullptr, b };
        }
        return {};
    };
    for (auto* b : blocks) if (b->type == type && b->image == image) if (Mem m = fit(b); m.block) return m;
    VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO }; ai.allocationSize = std::max<VkDeviceSize>(r.size, 64 << 20); ai.memoryTypeIndex = type;
    auto* b = new MemBlock{ VK_NULL_HANDLE, type, image, nullptr, ai.allocationSize, {} }; { Slow t("allocate", (u32)(ai.allocationSize >> 10)); VKC(vkAllocateMemory(vk.dev, &ai, nullptr, &b->m)); }
    if (want & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) VKC(vkMapMemory(vk.dev, b->m, 0, VK_WHOLE_SIZE, 0, (void**)&b->map));
    b->free[0] = b->size; blocks.push_back(b); return fit(b);
}
static void mem_give(Mem& m) {
    if (!m.block) return;
    std::lock_guard g(mem_mutex); auto& f = m.block->free; auto it = f.emplace(m.off, m.size).first;
    if (auto n = std::next(it); n != f.end() && it->first + it->second == n->first) { it->second += n->second; f.erase(n); }
    if (it != f.begin()) { auto p = std::prev(it); if (p->first + p->second == it->first) { p->second += it->second; f.erase(it); it = p; } }
    if (it->second == m.block->size && m.block->size > 64 << 20) { vkFreeMemory(vk.dev, m.block->m, nullptr); blocks.erase(std::find(blocks.begin(), blocks.end(), m.block)); delete m.block; } // keep ordinary blocks for reuse
    m = {};
}
Buffer buffer_create(VkDeviceSize size, VkBufferUsageFlags usage, bool host, bool cached) {
    Buffer b; b.size = size; VkBufferCreateInfo ci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; ci.size = size; ci.usage = usage; VKC(vkCreateBuffer(vk.dev, &ci, nullptr, &b.b));
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(vk.dev, b.b, &r);
    b.mem = mem_take(r, host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, cached ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0, false);
    VKC(vkBindBufferMemory(vk.dev, b.b, b.mem.m, b.mem.off)); return b;
}
// Where the processor can write to all of the card's own memory (Resizable BAR; a processor's built-in graphics), what draws need goes straight there: no copy before every batch, and the shaders' constants do not
// come over the bus each time they are read. The plain 256 MB window of other cards is too small for it: false. least: how large the card's memory has to be.
static bool direct_memory(VkDeviceSize least) {
    static const char* e = getenv("KZ_DIRECT"); if (e && *e == '0') return false; constexpr VkMemoryPropertyFlags F = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkDeviceSize most = 0; for (u32 i = 0; i < vk.mem.memoryHeapCount; i++) if (vk.mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) most = std::max(most, vk.mem.memoryHeaps[i].size);
    for (u32 i = 0; i < vk.mem.memoryTypeCount; i++) if ((vk.mem.memoryTypes[i].propertyFlags & F) == F && vk.mem.memoryHeaps[vk.mem.memoryTypes[i].heapIndex].size == most) return most >= least; return false;
}
static Buffer buffer_direct(VkDeviceSize size, VkBufferUsageFlags usage) { // {}: this buffer cannot be there
    Buffer b; b.size = size; VkBufferCreateInfo ci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; ci.size = size; ci.usage = usage; VKC(vkCreateBuffer(vk.dev, &ci, nullptr, &b.b)); VkMemoryRequirements r; vkGetBufferMemoryRequirements(vk.dev, b.b, &r);
    constexpr VkMemoryPropertyFlags F = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT; bool can = false; for (u32 i = 0; i < vk.mem.memoryTypeCount; i++) can |= (r.memoryTypeBits >> i & 1) && (vk.mem.memoryTypes[i].propertyFlags & F) == F;
    if (!can) { vkDestroyBuffer(vk.dev, b.b, nullptr); return {}; } b.mem = mem_take(r, F, 0, false); VKC(vkBindBufferMemory(vk.dev, b.b, b.mem.m, b.mem.off)); return b;
}
void buffer_destroy(Buffer& b) { if (b.b) { vkDestroyBuffer(vk.dev, b.b, nullptr); mem_give(b.mem); } b = {}; }

static VkImageAspectFlags aspect_of(VkFormat f) {
    switch (f) { case VK_FORMAT_D16_UNORM: case VK_FORMAT_D32_SFLOAT: return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_D32_SFLOAT_S8_UINT: return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT; default: return VK_IMAGE_ASPECT_COLOR_BIT; }
}
Image* image_create(const ImageDesc& d) {
    static std::atomic<u32> uid{ 1 }; auto* i = new Image; i->fmt = d.fmt; i->w = d.w; i->h = d.h; i->d = d.d; i->levels = d.levels; i->layers = d.layers; i->samples = d.samples; i->cube = d.cube; i->mutable_fmt = d.mutable_fmt; i->aspect = aspect_of(d.fmt); i->uid = uid++;
    VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO }; ci.imageType = d.d > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D; ci.format = d.fmt; ci.extent = { d.w, d.h, d.d }; ci.mipLevels = d.levels; ci.arrayLayers = d.layers;
    ci.samples = (VkSampleCountFlagBits)d.samples; ci.usage = d.usage; ci.flags = (d.cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0) | (d.mutable_fmt ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0);
    { Slow t("create image", i->w << 16 | i->h); VKC(vkCreateImage(vk.dev, &ci, nullptr, &i->i)); } if (static const bool log = getenv("KZ_IMAGE_LOG") != nullptr; log) kz_log("image 0x%llx: %ux%u, format %d, usage %x, %u samples", (unsigned long long)i->i, d.w, d.h, d.fmt, d.usage, d.samples); // tests: which one the checking layer means
    VkMemoryRequirements r; vkGetImageMemoryRequirements(vk.dev, i->i, &r);
    i->mem = mem_take(r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, true); VKC(vkBindImageMemory(vk.dev, i->i, i->mem.m, i->mem.off)); return i;
}
void image_destroy_now(Image* i) { for (auto& [k, v] : i->views) vkDestroyImageView(vk.dev, v, nullptr); vkDestroyImage(vk.dev, i->i, nullptr); mem_give(i->mem); delete i; }
VkImageView image_view(Image* i, VkImageViewType type, VkFormat fmt, VkImageAspectFlags aspect, u32 swizzle, u32 first, u32 levels) {
    if (!levels) levels = i->levels - first;
    u64 key = (u64)fmt << 32 | (u64)type << 28 | (u64)aspect << 24 | (u64)swizzle << 10 | first << 5 | levels; if (fmt != i->fmt && !i->mutable_fmt) kz_fatal(nullptr, "view format %d of an image with format %d", fmt, i->fmt);
    if (i->last_view && i->last_key == key) return i->last_view;
    VkImageView& v = i->views[key]; if (v) { i->last_key = key; return i->last_view = v; }
    static const VkComponentSwizzle s[] = { VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE };
    VkImageViewCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO }; ci.image = i->i; ci.viewType = type; ci.format = fmt; ci.subresourceRange = { aspect, first, levels, 0, i->layers };
    if (swizzle != SW_ID) ci.components = { s[swizzle & 7], s[swizzle >> 3 & 7], s[swizzle >> 6 & 7], s[swizzle >> 9 & 7] };
    VKC(vkCreateImageView(vk.dev, &ci, nullptr, &v)); return v;
}

// ---- batches
static Batch batches[BATCHES]; static u64 next_id = 1, finished = 0; static u64 ring_head, ring_tail, vring_head, vring_tail; static Buffer vstage; static bool vring_there; // vring_there: vertices are written where the shaders read them (direct_memory)
static std::deque<Batch*> work; static std::mutex work_mutex; static std::condition_variable work_cv, sent_cv; static std::thread recorder; static bool quit;
u64 batch_finished() { return finished; }
bool batch_busy() { return finished + 1 < cur->id; }
static void batch_open() { // next_id - 1 is the newest batch
    Batch& b = batches[next_id % BATCHES]; if (next_id > BATCHES) batch_wait(next_id - BATCHES);
    b.shown.wait(false); b.id = next_id++; b.cmds.clear(); b.draws.clear(); b.passes.clear(); b.fns.clear(); b.pre.clear(); b.uploads.clear(); b.regions.clear(); b.chores.clear(); b.chores_taken = b.chores_done = 0; b.pre_waits = false; b.query_count = 0; b.present = {}; b.submitted = false; b.ring_end = ring_head; b.vring_begin = b.vring_end = vring_head; cur = &b;
}
// ---- copies that are put off
static u64 settled;                                                    // all chores of the batches up to this one are done
static std::vector<u64> read_by;                                       // per 4 KB page of guest memory: the last batch with a chore that reads it
// On, for testing by the player (KZ_CHORES=0 turns it off). The engine may reuse memory as soon as the queue has read past a draw (the get pointer), without a label, and a copy put
// off until then could read what the engine has already written there. No such case has been seen (the white ground of 15 December was the IO mapping), and no gain was measurable either.
static bool chores_on = [] { const char* e = getenv("KZ_CHORES"); return !e || *e != '0'; }();
static void chores_run(Batch& b) { const u32 n = (u32)b.chores.size(); for (u32 k; (k = b.chores_taken.fetch_add(8, std::memory_order_relaxed)) < n;) { const u32 e = std::min(k + 8, n); for (u32 i = k; i < e; i++) b.chores[i].run(b.chores[i]); b.chores_done.fetch_add(e - k, std::memory_order_release); } }
static void chores_wait(const Batch& b) { const u32 n = (u32)b.chores.size(); for (u32 i = 0; b.chores_done.load(std::memory_order_acquire) < n; i++) if (i < 2000) _mm_pause(); else SwitchToThread(); }
// KZ_CHORE_CHECK=1: was the memory still what it was when the copy was put off? Says how late the copy came.
static const bool check = [] { const char* e = getenv("KZ_CHORE_CHECK"); return e && *e == '1'; }();
static void checked(const Chore& c) {
    static std::atomic<u64> all, wrong, worst; const double late = (gcm_time_ns() - c.when) / 1e6; all++; if ((u64)late > worst) worst = (u64)late;
    if (hash_bytes(c.src, c.n) != c.sum) { const u64 n = ++wrong; if (n <= 40 || n % 1000 == 0) kz_log("chores: %08llX, %u bytes (%s) changed before they were copied, %.1f ms late; %llu of %llu copies wrong", (unsigned long long)(c.src - g_mem), c.n, c.a ? "texture" : "vertices", late, (unsigned long long)n, (unsigned long long)all.load()); }
    else if (const u64 n = all; n % 200000 == 0) kz_log("chores: %llu copies, %llu wrong, at most %llu ms late", (unsigned long long)n, (unsigned long long)wrong.load(), (unsigned long long)worst.load());
    c.then(c);
}
void chore(const Chore& given) {
    // Pictures in memory that the game shares with the RSX (30000000 on: the frames of films) are copied at once: those pages cannot be protected (watch.cpp), so a new frame written over the old one goes unnoticed.
    const u64 src = (u64)(given.src - g_mem); if (!chores_on || (given.a && src >= 0x30000000 && src < 0xC0000000)) { given.run(given); return; }
    Chore c = given; if (check) { c.then = c.run; c.run = checked; c.sum = hash_bytes(c.src, c.n); c.when = gcm_time_ns(); }
    if (read_by.empty()) read_by.resize(1u << 20); const u64 at = (u64)(c.src - g_mem); for (u64 p = at >> 12; p <= (at + c.n - 1) >> 12; p++) read_by[p] = cur->id;
    cur->chores.push_back(c);
}
void chores_settle() {
    for (u64 id = std::max(settled, cur->id > BATCHES ? cur->id - BATCHES : 0) + 1; id < cur->id; id++) { Batch& b = batches[id % BATCHES]; if (b.id == id && !b.submitted.load()) { chores_run(b); chores_wait(b); } }
    for (auto& c : cur->chores) c.run(c); cur->chores.clear(); settled = cur->id - 1;
}
void chores_before_write(u32 ea, u32 size) { if (read_by.empty() || !size) return; for (u64 p = ea >> 12, e = ((u64)ea + size - 1) >> 12; p <= e; p++) if (read_by[p] > settled) { chores_settle(); return; } }
void (*batch_closing)();
void batch_submit() {
    if (batch_closing) batch_closing();
    cur->ring_end = ring_head; cur->vring_end = vring_head;
    { std::lock_guard g(work_mutex); work.push_back(cur); } work_cv.notify_one(); batch_open();
}
u64 stat_gpu_ns; std::atomic<u64> stat_vring_bytes;
// KZ_GPU_PASSES=FROM,SECONDS[,FILE]: the GPU's time for each render pass and each group of copies (the time from the end of the one before), summed by target and size.
static constexpr u32 MARKS = 1024; static double marks_from, marks_for; static char marks_file[200] = "build/runs/passes.txt"; const bool marks_on = [] { const char* e = getenv("KZ_GPU_PASSES"); return e && sscanf(e, "%lf,%lf,%199s", &marks_from, &marks_for, marks_file) >= 2; }();
struct PassTime { u64 ns = 0; u32 n = 0, draws = 0; }; static std::map<std::array<u32, 5>, PassTime> pass_times; static u64 marks_t0 = gcm_time_ns(), marks_flips; static std::map<u32, const char*>* names;
static void marks_read(Batch& b) {
    if (b.marks.empty()) return; const double now = (gcm_time_ns() - marks_t0) / 1e9; static bool done; if (done || now < marks_from) { if (!done) marks_flips = gcm_flips(); return; }
    std::vector<u64> t(b.marks.size() + 2); if (vkGetQueryPoolResults(vk.dev, b.times, 0, (u32)t.size(), t.size() * 8, t.data(), 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) != VK_SUCCESS) return;
    u64 last = t[0]; for (size_t i = 0; i < b.marks.size(); i++) {
        const u64 m = b.marks[i]; std::array<u32, 5> key{ 0, 0, 0, 0, 0 }; u32 draws = 0; if (m >> 62 == 1) { auto& w = b.fn_names[m & 0xFFFF]; key[0] = w.second; static std::map<u32, const char*> seen; seen[w.second] = w.first; names = &seen; } else if (m >> 63) { const PassBegin& p = b.passes[m & 0xFFFF]; key = { p.target, p.depth, p.w, p.h, p.formats }; draws = (u32)(m >> 16 & 0xFFFF); }
        auto& q = pass_times[key]; q.ns += (u64)((std::max(t[i + 2], last) - last) * (double)vk.props.limits.timestampPeriod); q.n++; q.draws += draws; last = std::max(last, t[i + 2]); }
    if (now < marks_from + marks_for) return; done = true; const double frames = (double)(gcm_flips() - marks_flips); std::vector<std::pair<std::array<u32, 5>, PassTime>> v(pass_times.begin(), pass_times.end()); std::sort(v.begin(), v.end(), [](auto& x, auto& y) { return x.second.ns > y.second.ns; });
    if (FILE* f = fopen(marks_file, "w")) { double all = 0; for (auto& [k, p] : v) all += p.ns; fprintf(f, "%.0f frames, %.3f ms a frame\n", frames, all / frames / 1e6); for (auto& [k, p] : v) if (!k[2] && k[0]) fprintf(f, "%7.3f ms  x%-6.2f  %s, line %u\n", p.ns / frames / 1e6, p.n / frames, names ? (*names)[k[0]] : "", k[0]); else fprintf(f, "%7.3f ms  x%-6.2f %7.1f draws  %s %08X depth %08X %ux%u, %u colour targets\n", p.ns / frames / 1e6, p.n / frames, p.draws / frames, k[2] ? "pass  " : "copies", k[0], k[1], k[2], k[3], k[4]); fclose(f); kz_log("gpu: pass times written to %s", marks_file); }
}
#ifndef _WIN32
static PFN_vkGetCalibratedTimestampsEXT calibrate;
static void frame_done(u64 gpu) { // when the screen could have this frame: the GPU's clock against the processor's, compared once a second (display_sync.cpp follows the screen with it)
    static u64 pair[2], next; if (const u64 now = gcm_time_ns(); now >= next) { next = now + 1000000000; VkCalibratedTimestampInfoEXT i[2]{ { VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, nullptr, VK_TIME_DOMAIN_DEVICE_EXT }, { VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, nullptr, VK_TIME_DOMAIN_CLOCK_MONOTONIC_EXT } }; u64 off; if (calibrate(vk.dev, 2, i, pair, &off) != VK_SUCCESS) { calibrate = nullptr; return; } }
    const double done = pair[1] / 1e9 + (double)(s64)(gpu - pair[0]) * vk.props.limits.timestampPeriod / 1e9; display_frame_done(done); if (static const bool log = getenv("KZ_PRESENT_LOG") != nullptr; log) kz_log("done %.6f", done);
}
#endif
// Asking for a fence is a call into the kernel with Linux's drivers, and the engine asks several hundred times a frame: the time a batch writes at its end says it for nothing. (An old one, from before the GPU came to this batch: the fence is asked, as always.)
static bool may_be_done(const Batch& b) {
#ifdef _WIN32
    return true;
#else
    u64 t; return vkGetQueryPoolResults(vk.dev, b.times, 1, 1, sizeof t, &t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
#endif
}
static void retire(Batch& b) {
    if (marks_on) marks_read(b);
    if (u64 t[2]; vkGetQueryPoolResults(vk.dev, b.times, 0, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) { b.began = t[0]; b.ended = t[1]; u64 ns = (u64)((t[1] - t[0]) * (double)vk.props.limits.timestampPeriod); { static u64 before; const double k = vk.props.limits.timestampPeriod / 1e3; if (before) timeline("gpu gap", (u32)(s32)((double)(s64)(t[0] - before) * k), (u32)b.id); before = t[1]; } stat_gpu_ns += ns; timeline("gpu batch", (u32)(ns / 1000), (u32)b.id);
#ifndef _WIN32
        if (b.present.src && calibrate) frame_done(t[1]);
#endif
    }
    finished = b.id; ring_tail = b.ring_end; vring_tail = b.vring_end; auto d = std::move(b.done); b.done.clear(); for (auto& f : d) f();
}
void batch_wait(u64 id) {
    if (id >= cur->id) { if (id > cur->id) kz_fatal(nullptr, "waiting for a batch that does not exist"); batch_submit(); }
    while (finished < id) {
        Batch& b = batches[(finished + 1) % BATCHES];
        { std::unique_lock g(work_mutex); sent_cv.wait(g, [&] { return b.submitted.load(); }); }
        if (vkGetFenceStatus(vk.dev, b.fence) != VK_SUCCESS) {
            LARGE_INTEGER f, s, e; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&s); VkResult r = vkWaitForFences(vk.dev, 1, &b.fence, VK_TRUE, 10000000000ull);
            if (r != VK_SUCCESS) kz_fatal(nullptr, "vulkan: the GPU did not finish batch %llu (%d)", b.id, r);
            QueryPerformanceCounter(&e); stat_waits++; stat_wait_us += (e.QuadPart - s.QuadPart) * 1000000 / f.QuadPart;
        }
        retire(b);
    }
}
void batch_poll() { while (finished + 1 < cur->id) { Batch& b = batches[(finished + 1) % BATCHES]; if (!b.submitted.load() || !may_be_done(b) || vkGetFenceStatus(vk.dev, b.fence) != VK_SUCCESS) return; retire(b); } }
// One batch more than it seems to need: a draw that is being put together may still carry the object into the next batch, if making room
// for its data submits the current one.
void release_later(std::function<void()> f) { cur->done.push_back([f = std::move(f)] { cur->done.push_back(f); }); }
void image_release(Image* i) { if (i) release_later([i] { image_destroy_now(i); }); }

static RingPtr take(Buffer& b, VkDeviceSize cap, u64& head, u64& tail, u32 size, u32 align, u32 phase) {
    u64 at = (head + align - 1) / align * align + phase; if (at % cap + size > cap) at = (at / cap + 1) * cap + phase;
    if (at + size - tail > cap) kz_fatal(nullptr, "gpu: upload ring overrun by %u bytes, ring_room() was not asked for enough", size);
    head = at + size; return { b.mem.map + at % cap, (u32)(at % cap) };
}
void ring_room(u64 bytes, u64 vertex_bytes) {
    if (bytes > RING_SIZE / 2 || vertex_bytes > VRING_SIZE / 2) kz_fatal(nullptr, "gpu: one operation needs %llu + %llu bytes of upload memory", bytes, vertex_bytes);
    auto fits = [](u64 head, u64 tail, u64 cap, u64 n) { u64 at = head % cap + n > cap ? (head / cap + 1) * cap : head; return at + n - tail <= cap; }; // counts the part lost by wrapping
    while (!fits(ring_head, ring_tail, RING_SIZE, bytes) || !fits(vring_head, vring_tail, VRING_SIZE, vertex_bytes)) batch_wait(finished + 1);
    // The sum fits without wrapping or after one wrap, but single pieces may still straddle the end: skip the tail now.
    if (ring_head % RING_SIZE + bytes > RING_SIZE) ring_head = (ring_head / RING_SIZE + 1) * RING_SIZE;
    if (vring_head % VRING_SIZE + vertex_bytes > VRING_SIZE) vring_head = (vring_head / VRING_SIZE + 1) * VRING_SIZE;
}
RingPtr ring_alloc(u32 size, u32 align) { return take(ring, RING_SIZE, ring_head, ring_tail, size, align, 0); }
RingPtr vring_alloc(u32 size, u32 phase) { RingPtr r = take(vstage, VRING_SIZE, vring_head, vring_tail, size, 4, phase); if (vring_there) r.p = vmem.mem.map + vmem_ring_base + r.off; r.off += (u32)vmem_ring_base; return r; }

struct Use { VkPipelineStageFlags stage; VkAccessFlags read, write; };
static Use use_of(VkImageLayout l) {
    switch (l) {
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: return { VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT };
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL: return { VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT };
    case VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL: return { VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT }; // the lights: depth read by the shaders and the test, stencil written
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL: return { VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, 0 };
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return { VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0 };
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return { VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_ACCESS_TRANSFER_WRITE_BIT };
    case VK_IMAGE_LAYOUT_UNDEFINED: return { VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, 0 };
    case VK_IMAGE_LAYOUT_GENERAL: return { VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT }; // a storage image of a compute shader (post_kz3.cpp)
    default: kz_fatal(nullptr, "image layout %d", l);
    }
}
static void barrier(VkCommandBuffer cb, VkImage i, VkImageAspectFlags a, VkImageLayout from, VkImageLayout to) {
    Use f = use_of(from), t = use_of(to); VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER }; b.srcAccessMask = f.write; b.dstAccessMask = t.read | t.write; b.oldLayout = from; b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = i; b.subresourceRange = { a, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
    vkCmdPipelineBarrier(cb, f.stage, t.stage, 0, 0, nullptr, 0, nullptr, 1, &b);
}
void image_use(Image* i, VkImageLayout to, bool will_write) {
    i->last_batch = cur->id; bool attachment = to == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL || to == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL || to == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL;
    // Attachments: the render pass has its own dependencies. They say nothing of shaders, which read the depth while it is attached (water, glass, soft particles): every pass stores it again at its end, and without a barrier
    // the next pass could read it before that is through. NVIDIA does not mind; K3XPC's issue 46 is an Intel Arc on which just these flicker. KZ_DEPTH_WAIT=0: as it was.
    static const bool depth_wait = [] { const char* e = getenv("KZ_DEPTH_WAIT"); return !e || *e != '0'; }();
    if (i->layout == to && (attachment ? !(depth_wait && to == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL) : !(i->written || will_write))) { i->written |= will_write; return; }
    VkImage h = i->i; VkImageAspectFlags a = i->aspect; VkImageLayout from = i->layout; cmd_fn([=](VkCommandBuffer cb) { barrier(cb, h, a, from, to); }); i->layout = to; i->written = will_write;
}
void pre_upload(Image* i, const VkBufferImageCopy* regions, u32 count) {
    VkImage h = i->i; VkImageAspectFlags a = i->aspect; VkImageLayout to = a & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (i->last_batch == cur->id) kz_fatal(nullptr, "gpu: upload to an image that this batch already uses");
    cur->uploads.push_back({ h, a, i->layout, to, i->last_batch > finished, (u32)cur->regions.size(), count }); cur->regions.insert(cur->regions.end(), regions, regions + count);
    i->layout = to; i->written = false;
}

// ---- window and swapchain, owned by the recorder thread except for the message loop
static std::atomic<u32> win_size{ 0 }; static VkSurfaceKHR surface; static VkSwapchainKHR swap; static std::vector<VkImage> swap_images; static std::vector<VkSemaphore> sem_render; static VkSemaphore sem_acquire[BATCHES + 1]; static u32 acquire_at, swap_w, swap_h;
static bool fullscreen;
// The FPS counter is drawn over the picture in a pass of its own (counter.cpp): the swapchain's images are also attachments.
std::atomic<u32> present_height{ 0 }; static VkRenderPass over_rp; static std::vector<VkImageView> swap_views; static std::vector<VkFramebuffer> swap_fbs;
// DISPLAY MODE (PC SETTINGS > DISPLAY): a window, BORDERLESS (a window over the whole monitor, which Windows still composes; quick to switch away from) or FULLSCREEN (the same window, and the swapchain
// may take the monitor for itself: VK_EXT_full_screen_exclusive, ALLOWED; borderless is DISALLOWED). F11 and Alt+Enter switch between a window and the chosen kind for this run.
static std::atomic<int> window_mode{ 0 }; static std::atomic<bool> swap_again{ false }; static bool present_free; static bool exclusive_ok; static int exclusive_told = -1;
static PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR surface_caps2;
// The display driver may never come back from a call (issue 24, an RX 7900 XT: in the second new swapchain after images had stopped coming; it did once the player had left the window). in_driver: since when the shower is in one,
// 0: it is not. The window's thread looks twice a second; after 1.5 s it minimises the window and brings it back, which takes the screen away from the driver and gives it back, as leaving the game does by hand.
static std::atomic<u64> in_driver{ 0 }; static std::atomic<u32> window_away{ 0 }; struct InDriver { InDriver() { in_driver = gcm_time_ns(); } ~InDriver() { in_driver = 0; } };
#ifdef _WIN32
HWND window; static constexpr UINT WM_DISPLAY_MODE = WM_APP + 7, WM_PICTURE_SHAPE = WM_APP + 8, WM_AWAY = WM_APP + 9; constexpr UINT_PTR TIMER_LOOK = 71, TIMER_BACK = 72;
static void away_and_back(HWND h) { if (IsIconic(h)) return; window_away++; ShowWindow(h, SW_MINIMIZE); SetTimer(h, TIMER_BACK, 400, nullptr); }
static void driver_look(HWND h) {
    static u64 of, next; static u32 tries; const u64 since = in_driver, now = gcm_time_ns(); if (!since || now - since < 1500000000ull) return; if (of != since) { of = since; next = 0; tries = 0; }
    if (now < next || tries >= 5) return; next = now + 4000000000ull; tries++; kz_log("display: the driver has not come back for %.1f s: the window goes away and comes back (%u)", (now - since) / 1e9, tries); away_and_back(h);
}
static void set_fullscreen(HWND h, bool on);
static void apply_mode(HWND h, int m) { window_mode = m; set_fullscreen(h, m != 0); swap_again = true; kz_log("display: %s", m == 0 ? "a window" : m == 1 ? "borderless" : "fullscreen"); }
// A window takes the shape of the picture: its height stays, unless it would be wider than the screen.
static void window_shape(HWND h, int lines) {
    if (fullscreen || IsZoomed(h) || IsIconic(h)) return; MONITORINFO mi{ sizeof mi }; GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi); RECT c, r; GetClientRect(h, &c); GetWindowRect(h, &r); static int want, w0, h0; if (!lines) lines = want && c.right == w0 && c.bottom == h0 ? want : c.bottom; want = lines; // the height it had before a wide shape made it lower
    const float shape = picture_shape(); const int ex = (r.right - r.left) - c.right, ey = (r.bottom - r.top) - c.bottom, room = mi.rcWork.right - mi.rcWork.left - ex; int w = (int)(lines * shape + .5f); if (w > room) { w = room; lines = (int)(w / shape + .5f); }
    const int x = std::max((int)mi.rcWork.left, std::min((int)r.left, (int)mi.rcWork.right - w - ex)), y = std::max((int)mi.rcWork.top, std::min((int)r.top, (int)mi.rcWork.bottom - lines - ey)); SetWindowPos(h, nullptr, x, y, w + ex, lines + ey, SWP_NOZORDER | SWP_NOACTIVATE); GetClientRect(h, &c); w0 = c.right; h0 = c.bottom;
}
void picture_shape_post() { if (window) PostMessageW(window, WM_PICTURE_SHAPE, 0, 0); }
void display_mode_post() { if (window) PostMessageW(window, WM_DISPLAY_MODE, 0, 0); }
static void set_fullscreen(HWND h, bool on) { // a borderless window over the whole monitor
    static WINDOWPLACEMENT before{ sizeof before }; if (on == fullscreen) return; fullscreen = on;
    if (on) {
        MONITORINFO mi{ sizeof mi }; GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi); GetWindowPlacement(h, &before); SetWindowLongPtrW(h, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(h, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED);
    } else { SetWindowLongPtrW(h, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE); SetWindowPlacement(h, &before); SetWindowPos(h, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED); }
}
std::atomic<bool> kz_bug_key{ false };                           // F9: record this moment for diagnosis (rsx_main.cpp)
bool (*kz_window_close)() = nullptr;                             // asks the game to quit; false when it cannot be asked yet
bool (*kz_window_message)(void* window, unsigned message, u64 w, s64 l, s64* result) = nullptr; // keyboard and mouse (kbm.cpp); true: dealt with
static LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if ((m == WM_KEYDOWN && w == VK_F11) || (m == WM_SYSKEYDOWN && w == VK_RETURN)) { if (!(l & 1 << 30)) { const int chosen = port_settings().display; apply_mode(h, fullscreen ? 0 : chosen ? chosen : 1); } return 0; }
    if (m == WM_DISPLAY_MODE) { apply_mode(h, port_settings().display); return 0; }
    if (m == WM_PICTURE_SHAPE) { window_shape(h, 0); return 0; }
    if (m == WM_AWAY) { away_and_back(h); return 0; }
    if (m == WM_TIMER && w == TIMER_LOOK) { driver_look(h); return 0; }
    if (m == WM_TIMER && w == TIMER_BACK) { KillTimer(h, TIMER_BACK); ShowWindow(h, SW_RESTORE); SetForegroundWindow(h); return 0; }
    if (m == WM_KEYDOWN && w == VK_F9) { if (!(l & 1 << 30)) kz_bug_key = true; return 0; }
    if (m == WM_SYSCHAR && w == VK_RETURN) return 0;             // no beep for Alt+Enter
    if (s64 r = 0; kz_window_message && kz_window_message(h, m, w, l, &r)) return r;
    if (m == WM_SETCURSOR && LOWORD(l) == HTCLIENT && fullscreen) { SetCursor(nullptr); return TRUE; }
    if (m == WM_SIZE) { win_size = (u32)l; return 0; }
    if (m == WM_CLOSE) { // the game gets five seconds to shut down in order; a second attempt ends it at once
        static bool asked; kz_log("window closed"); if (!asked && kz_window_close && kz_window_close()) { asked = true; std::thread([] { Sleep(5000); kz_log("the game did not quit in time"); kz_end(0); }).detach(); return 0; } kz_end(0); }
    if (m == WM_ERASEBKGND) return 1;
    return DefWindowProcW(h, m, w, l);
}
static void window_main(std::atomic<bool>* up) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); SetThreadDescription(GetCurrentThread(), L"window and input"); // the mouse and the keyboard come through here: the game's busy threads must not hold them up
    WNDCLASSW c{}; c.lpfnWndProc = wnd_proc; c.hInstance = GetModuleHandleW(nullptr); c.lpszClassName = L"kz2"; c.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW); c.hIcon = LoadIconW(c.hInstance, MAKEINTRESOURCEW(1)); /* K3XPC's icon (runtime/res/k3xpc.rc) */
    if (!RegisterClassW(&c)) kz_log("window: RegisterClassW failed (%lu)", GetLastError());
    RECT r{ 0, 0, 1280, 720 }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    window = CreateWindowExW(0, L"kz2", L"Killzone 3", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, c.hInstance, nullptr); if (!window) kz_fatal(nullptr, "window: the game window cannot be made (CreateWindowExW, %lu)", GetLastError()); display_window(window); window_shape(window, 720);
    const char* e = getenv("KZ_FOCUS"); ShowWindow(window, e && *e == '1' ? SW_SHOW : SW_SHOWNOACTIVATE); apply_mode(window, port_settings().display); SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED); SetTimer(window, TIMER_LOOK, 500, nullptr); *up = true; up->notify_all();
    MSG m; while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
}
void set_window_title(const char* s) { if (window) SetWindowTextA(window, s); }
static void window_start(std::atomic<bool>* up) { std::thread(window_main, up).detach(); } static bool window_front() { return GetForegroundWindow() == window; }
static void window_leave() { const u32 away = window_away; PostMessageW(window, WM_AWAY, 0, 0); for (u32 i = 0; i < 100 && (window_away == away || IsIconic(window)); i++) Sleep(10); }
static void surface_make() { VkWin32SurfaceCreateInfoKHR si{ VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR }; si.hinstance = GetModuleHandleW(nullptr); si.hwnd = window; VKC(vkCreateWin32SurfaceKHR(vk.inst, &si, nullptr, &surface)); }
static void window_extensions(std::vector<const char*>& ext) { ext = { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME }; }
#else
#include "window.inc"
#endif
// The driver may lose the window's surface (VK_ERROR_SURFACE_LOST_KHR). Vulkan's answer: a new surface for the same window and a new
// swapchain; the frame is skipped. (A surface lost every time meant no window at all: its class was not registered, see window_main.)
static std::atomic<int> surface_lost_in_a_row{ 0 };
// The window's image for the next frame is asked for right after a frame has been shown. The display gives an image back 0.4 to 0.7 ms after it was asked for (up to 2.6 ms), and the GPU, which
// had to wait for that before it could copy the picture into it, stood still that long in every frame. Asked for a frame ahead, the image is mostly free when it is needed (+1.3 % frames). Only UNCAPPED: with a limit there is time enough. KZ_ACQUIRE_EARLY=0: as before.
static struct { u32 image = ~0u; VkSemaphore ready; } early_image;
// Pictures are shown by a thread of their own, so that each can go out at its time (pacing.cpp) without anybody waiting for it: the recorder hands over the image, the fence behind it says when the GPU is done.
// The queue may be used by one thread at a time (queue_lock), and the swapchain is the shower's. Whoever takes the swapchain away lets the shower finish first (show_all).
static std::mutex queue_lock, show_lock; static std::condition_variable show_cv; struct ToShow { u32 image; u64 world; Batch* b; }; static std::deque<ToShow> to_show; static bool show_busy, show_quit, shower_gone; static std::thread shower; static thread_local bool is_shower;
// It also asks for the images, one ahead: with a limit the display gives one back at a refresh, and the recorder, which asked itself, stood still for 0.4 ms in every frame (2 % of the frames).
// Until 29 Dec 2026 the GPU itself waited (a semaphore) for the display to give the image back. When that never came, every later picture waited behind it, and with them the jobs that need the GPU's results: the game stood
// still and ended after 10 s (issue 24). Now the display answers to a fence, only this thread waits for it, and the recorder gets an image once it is really free. One that does not come within 1 s: a new swapchain.
// The player's log of 1.0.6 then showed the driver itself hanging in the second new one, which the recorder made. So the shower makes them too: the recorder only says what it wants (asked, rebuild) and takes images. While none
// come it does not wait (dry_now): frames are made and not shown, and the game goes on. A display that failed: the old swapchain is left alone (waiting for it or taking it down may hang), from then on each frame is shown at once
// (no queue in the driver), and from the second time in a row on the window goes away and comes back. All under show_lock but `careful` and `dry`, the shower's own.
// by_semaphore (issue 35, an Arc 140V: black since 1.0.6): Intel's driver for Windows never signals the fence, not even for the first image of a new swapchain, which nobody has used yet. There the GPU waits as it did until 1.0.5
// and still does in K2XPC, which works on that PC. Any other driver whose very first fence does not come within half a second goes over to it as well. KZ_ACQUIRE_BY=fence or semaphore: tests; KZ_FENCE_NEVER=1: as if this driver were such a one.
static bool by_semaphore = false; // set before the shower starts, then the shower's own
struct Free { u32 image; VkFence came; u64 asked; VkSemaphore ready = VK_NULL_HANDLE; }; static std::deque<Free> free_images, asked_images; static std::vector<VkFence> spare_fences; static bool fetch = false; // under show_lock
static struct { u32 size = 0; bool hdr = false, free = false, any = false; } asked; static bool rebuild = false, making = false, lost = false, held = false, dark = false, dry_now = false; static bool failed = false, careful = false; static std::atomic<bool> in_a_row_told{ false }; static std::atomic<u32> dry{ 0 }; static u32 in_a_row = 0; static u64 dry_at = 0; static std::vector<VkSwapchainKHR> left_alone; // making: a swapchain is being made, and the images that lie ready are still the old one's; held: the recorder has an image; dark: there is nothing to show on (minimised); failed: the next swapchain follows one that hung
static void shower_main(); static void show_all() { if (is_shower) return; std::unique_lock g(show_lock); fetch = false; show_cv.notify_all(); show_cv.wait(g, [] { return to_show.empty() && !show_busy; }); }
static VkResult next_image(u64 patience, VkSemaphore* ready, u32* image) {
    if (!pace_on()) { *ready = sem_acquire[acquire_at++ % (BATCHES + 1)]; return vkAcquireNextImageKHR(vk.dev, swap, patience, *ready, VK_NULL_HANDLE, image); }
    std::unique_lock g(show_lock); show_cv.wait_for(g, std::chrono::nanoseconds(dry_now ? 0 : patience), [] { return !rebuild && !making && (dark || !free_images.empty()); }); if (!rebuild && !making && dark) return VK_NOT_READY; if (rebuild || making || free_images.empty()) { dry_now = true; return VK_TIMEOUT; }
    dry_now = false; held = true; *ready = free_images.front().ready; *image = free_images.front().image; if (free_images.front().came) spare_fences.push_back(free_images.front().came); free_images.pop_front(); g.unlock(); show_cv.notify_all(); return VK_SUCCESS;
}
static void early_drop() { // the images are about to go. The display may still signal the semaphore, so it is given up, not used again
    VkSemaphoreCreateInfo si{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO }; auto give_up = [&](VkSemaphore s) { for (auto& x : sem_acquire) if (x == s) VKC(vkCreateSemaphore(vk.dev, &si, nullptr, &x)); };
    { std::lock_guard g(show_lock); for (auto& f : free_images) if (f.came) spare_fences.push_back(f.came); else give_up(f.ready); free_images.clear(); asked_images.clear(); } /* fences still asked with are given up too */ if (early_image.image != ~0u) { early_image.image = ~0u; give_up(early_image.ready); }
}
static void early_acquire() {
    static const bool on = [] { const char* e = getenv("KZ_ACQUIRE_EARLY"); return !e || *e != '0'; }(); if (!on || !present_free || !swap || early_image.image != ~0u) return;
    u32 image = ~0u; const VkSemaphore x = sem_acquire[acquire_at % (BATCHES + 1)]; const VkResult r = vkAcquireNextImageKHR(vk.dev, swap, 0, x, VK_NULL_HANDLE, &image); // no image or an error: the next frame asks again and deals with it
    if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) { acquire_at++; early_image.image = image; early_image.ready = x; }
}
static void idle_wait() { std::lock_guard g(queue_lock); vkDeviceWaitIdle(vk.dev); }
static void surface_again() {
    show_all();
    if (++surface_lost_in_a_row > 50) kz_fatal(nullptr, "vulkan: the window's surface was lost 50 times in a row; it cannot be shown");
    if (!failed) idle_wait(); early_drop(); if (swap) { vkDestroySwapchainKHR(vk.dev, swap, nullptr); swap = VK_NULL_HANDLE; swap_images.clear(); } swap_w = swap_h = 0;
    vkDestroySurfaceKHR(vk.inst, surface, nullptr); surface = VK_NULL_HANDLE;
    surface_make();
    kz_log("vulkan: the window's surface was lost; made again (%d)", surface_lost_in_a_row.load());
}
// HDR (hdr.cpp): the swapchain is HDR10 then, and the picture is drawn onto it with glsl/hdr.frag. With something laid over it (the FPS counter) both are put together first as without HDR, on `page`.
static bool swap_hdr, hdr_asked; static VkRenderPass hdr_rp; static PFN_vkSetHdrMetadataEXT hdr_metadata; static bool colour_spaces; static float hdr_told; static struct { VkImage i; VkDeviceMemory m; VkImageView v; VkFramebuffer fb; VkDescriptorSet set; } page;
static bool lists_hdr() { if (!colour_spaces || !surface) return false; u32 n = 0; if (vkGetPhysicalDeviceSurfaceFormatsKHR(vk.phys, surface, &n, nullptr) || !n) return false; std::vector<VkSurfaceFormatKHR> f(n); if (vkGetPhysicalDeviceSurfaceFormatsKHR(vk.phys, surface, &n, f.data()) < 0) return false;
    for (auto& x : f) if (x.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 && x.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT) return true; return false; }
static const char* screen_shot() { static const char* const p = getenv("KZ_SCREEN_SHOT"); return p; } // tests: what goes to the screen itself, every KZ_SCREEN_EVERY'th frame, as PREFIX<frame>_<hdr or sdr>_<w>x<h>.raw (4 bytes per pixel)
static void page_drop() { if (page.fb) vkDestroyFramebuffer(vk.dev, page.fb, nullptr); if (page.v) vkDestroyImageView(vk.dev, page.v, nullptr); if (page.i) vkDestroyImage(vk.dev, page.i, nullptr); if (page.m) vkFreeMemory(vk.dev, page.m, nullptr); const VkDescriptorSet keep = page.set; page = {}; page.set = keep; } // nothing uses it: swap_create has waited
static void page_make() { // as large as the swapchain's images; only once something is laid over an HDR picture
    VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO }; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_B8G8R8A8_UNORM; ci.extent = { swap_w, swap_h, 1 }; ci.mipLevels = ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; VKC(vkCreateImage(vk.dev, &ci, nullptr, &page.i));
    VkMemoryRequirements r; vkGetImageMemoryRequirements(vk.dev, page.i, &r); VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO }; ai.allocationSize = r.size; u32 t = 0; while (t < vk.mem.memoryTypeCount && !(r.memoryTypeBits >> t & 1 && vk.mem.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) t++; if (t == vk.mem.memoryTypeCount) t = (u32)__builtin_ctz(r.memoryTypeBits); ai.memoryTypeIndex = t; VKC(vkAllocateMemory(vk.dev, &ai, nullptr, &page.m)); VKC(vkBindImageMemory(vk.dev, page.i, page.m, 0));
    VkImageViewCreateInfo vc{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO }; vc.image = page.i; vc.viewType = VK_IMAGE_VIEW_TYPE_2D; vc.format = ci.format; vc.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }; VKC(vkCreateImageView(vk.dev, &vc, nullptr, &page.v)); VkFramebufferCreateInfo fc{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO }; fc.renderPass = over_rp; fc.attachmentCount = 1; fc.pAttachments = &page.v; fc.width = swap_w; fc.height = swap_h; fc.layers = 1; VKC(vkCreateFramebuffer(vk.dev, &fc, nullptr, &page.fb));
    static VkSampler sampler; if (!page.set) { VkDescriptorPoolSize ps{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16 }; VkDescriptorPoolCreateInfo dp{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO }; dp.maxSets = 1; dp.poolSizeCount = 1; dp.pPoolSizes = &ps; VkDescriptorPool pool; VKC(vkCreateDescriptorPool(vk.dev, &dp, nullptr, &pool)); VkDescriptorSetAllocateInfo da{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO }; da.descriptorPool = pool; da.descriptorSetCount = 1; da.pSetLayouts = &set_tex; VKC(vkAllocateDescriptorSets(vk.dev, &da, &page.set)); VkSamplerCreateInfo sc{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO }; sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; VKC(vkCreateSampler(vk.dev, &sc, nullptr, &sampler)); }
    VkDescriptorImageInfo ii{ sampler, page.v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL }; VkWriteDescriptorSet w{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }; w.dstSet = page.set; w.descriptorCount = 1; w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &ii; vkUpdateDescriptorSets(vk.dev, 1, &w, 0, nullptr);
}
static Buffer shot_buffer; static u64 shot_n; static bool shot_due; // tests: screen_shot
static void shot_copy(VkCommandBuffer cb, VkImage t) { // after the frame is drawn, before it is shown
    static const u64 every = getenv("KZ_SCREEN_EVERY") ? strtoull(getenv("KZ_SCREEN_EVERY"), nullptr, 10) : 60; if (!(shot_due = shot_n++ % every == 0)) return; static u64 size; const u64 want = (u64)swap_w * swap_h * 4; if (size != want) { if (size) buffer_destroy(shot_buffer); shot_buffer = buffer_create(want, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true); size = want; }
    VkImageMemoryBarrier m{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER }; m.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; m.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT; m.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; m.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; m.srcQueueFamilyIndex = m.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; m.image = t; m.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &m); VkBufferImageCopy c{}; c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; c.imageExtent = { swap_w, swap_h, 1 }; vkCmdCopyImageToBuffer(cb, t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, shot_buffer.b, 1, &c);
    std::swap(m.oldLayout, m.newLayout); m.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT; m.dstAccessMask = 0; vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &m);
}
static void shot_write(const Present& p) { if (!shot_due) return; shot_due = false; { std::lock_guard g(queue_lock); vkQueueWaitIdle(vk.queue); } char n[80]; snprintf(n, sizeof n, "%06llu_%s%s_%ux%u.raw", (unsigned long long)shot_n - 1, swap_hdr ? "hdr" : "sdr", p.scene ? "_scene" : "", swap_w, swap_h); if (FILE* f = fopen((std::string(screen_shot()) + n).c_str(), "wb")) { fwrite(shot_buffer.mem.map, 1, (size_t)swap_w * swap_h * 4, f); fclose(f); } }
static void swap_create() {
    show_all(); if (static u32 n, away; display_dead(4 | 8) && ++n > 1) { away = window_away; while (display_dead(8) || (display_dead(4) && window_away == away)) Sleep(1); } // tests
    if (!failed) idle_wait(); /* the GPU is through with these images either way: the shower waits for each picture before it shows it */ early_drop(); VkSurfaceCapabilitiesKHR c; VkResult cr = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.phys, surface, &c);
    if (cr == VK_ERROR_SURFACE_LOST_KHR) { surface_again(); cr = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.phys, surface, &c); }
    if (cr == VK_ERROR_SURFACE_LOST_KHR) { surface_again(); return; } // the next frame tries again (swap is none)
    VKC(cr); swap_w = c.currentExtent.width; swap_h = c.currentExtent.height;
    if (!swap_w || !swap_h) return; // minimised
    u32 n = 0; vkGetPhysicalDeviceSurfacePresentModesKHR(vk.phys, surface, &n, nullptr); std::vector<VkPresentModeKHR> pm(n); vkGetPhysicalDeviceSurfacePresentModesKHR(vk.phys, surface, &n, pm.data()); if (static const bool fifo = getenv("KZ_FIFO") != nullptr; fifo) std::erase(pm, VK_PRESENT_MODE_MAILBOX_KHR); /* tests: as AMD's driver */
    VkSwapchainCreateInfoKHR ci{ VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR }; ci.surface = surface; static const u32 asked_images = [] { const char* e = getenv("KZ_SWAP_IMAGES"); return e ? (u32)atoi(e) : 0u; }(); const u32 least = asked_images ? asked_images : pm.end() != std::find_if(pm.begin(), pm.end(), [](VkPresentModeKHR m) { return m == VK_PRESENT_MODE_MAILBOX_KHR || m == VK_PRESENT_MODE_IMMEDIATE_KHR; }) ? 5u : 3u; /* with three Windows at times kept all of them for 10 to 30 ms, and the game stood still that long; the newest one is shown, so more of them add no delay (a queue in which each waits its turn would) */ ci.minImageCount = c.maxImageCount ? std::min(std::max(least, c.minImageCount), c.maxImageCount) : std::max(least, c.minImageCount); hdr_listed = lists_hdr(); swap_hdr = hdr_asked && hdr_listed; hdr_told = 0; const VkFormat format = swap_hdr ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_B8G8R8A8_UNORM; ci.imageFormat = format; ci.imageColorSpace = swap_hdr ? VK_COLOR_SPACE_HDR10_ST2084_EXT : VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    { static bool told; if (told != swap_hdr) { told = swap_hdr; kz_log("display: %s", swap_hdr ? "HDR10" : "without HDR"); } }
    ci.imageExtent = { swap_w, swap_h }; ci.imageArrayLayers = 1; ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (screen_shot() ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0); ci.preTransform = c.currentTransform; ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR; ci.clipped = VK_TRUE; ci.oldSwapchain = swap;
    // The engine paces itself on its own vertical blank, so the display must never hold the recorder back: newest image wins, without tearing. UNCAPPED shows each image at once
    // (it may tear): with MAILBOX NVIDIA's driver held a window to the monitor's refresh (144 of some 210 frames a second).
    auto has = [&](VkPresentModeKHR m) { return std::count(pm.begin(), pm.end(), m) != 0; }; present_free = k3vr::enabled || port_settings().fps == -1;
    ci.presentMode = (present_free || careful) && has(VK_PRESENT_MODE_IMMEDIATE_KHR) ? VK_PRESENT_MODE_IMMEDIATE_KHR : has(VK_PRESENT_MODE_MAILBOX_KHR) ? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_FIFO_KHR;
    { static int told = -1; if (told != (int)ci.presentMode) { told = (int)ci.presentMode; kz_log("display: %s", told == 0 ? careful && !present_free ? "each frame is shown at once, until the game is started again: the display had stopped giving images back" : "each frame is shown at once (UNCAPPED)" : told == 1 ? "the newest frame is shown at each refresh" : "frames wait for the refresh"); } }
#ifdef _WIN32
    VkSurfaceFullScreenExclusiveInfoEXT fe{ VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT }; VkSurfaceFullScreenExclusiveWin32InfoEXT fw{ VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT };
    // The driver takes the monitor by itself while the window covers it and is in front (ALLOWED). Taking it explicitly (APPLICATION_CONTROLLED) was refused by NVIDIA's driver 621 with
    // VK_ERROR_INITIALIZATION_FAILED, also with the window at the monitor's size and in front.
    if (exclusive_ok && window_mode != 0) {
        fe.fullScreenExclusive = window_mode == 2 ? VK_FULL_SCREEN_EXCLUSIVE_ALLOWED_EXT : VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT; fw.hmonitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST); fe.pNext = &fw; ci.pNext = &fe;
        if (window_mode == 2 && exclusive_told != 2) { VkPhysicalDeviceSurfaceInfo2KHR si{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR }; si.surface = surface; si.pNext = &fe; VkSurfaceCapabilitiesFullScreenExclusiveEXT fc{ VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_FULL_SCREEN_EXCLUSIVE_EXT }; VkSurfaceCapabilities2KHR c2{ VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR }; c2.pNext = &fc;
            const VkFullScreenExclusiveEXT keep = fe.fullScreenExclusive; fe.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT; if (surface_caps2 && surface_caps2(vk.phys, &si, &c2) == VK_SUCCESS) { exclusive_told = 2; kz_log("display: fullscreen; the driver %s", fc.fullScreenExclusiveSupported ? "can take the monitor for the game alone" : "cannot take the monitor for the game alone: it is borderless"); } fe.fullScreenExclusive = keep; }
    }
#endif
    VkSwapchainKHR old = swap; const VkResult sr = vkCreateSwapchainKHR(vk.dev, &ci, nullptr, &swap);
    if (sr == VK_ERROR_SURFACE_LOST_KHR) { swap = old; surface_again(); return; } VKC(sr); if (old && !failed) vkDestroySwapchainKHR(vk.dev, old, nullptr); if (failed) { if (old) left_alone.push_back(old); sem_render.clear(); } /* the display may still hold them */
    vkGetSwapchainImagesKHR(vk.dev, swap, &n, nullptr); swap_images.resize(n); vkGetSwapchainImagesKHR(vk.dev, swap, &n, swap_images.data());
    if (!over_rp) { TargetKey k; k.color[0] = (u16)VK_FORMAT_B8G8R8A8_UNORM; over_rp = render_pass(k); } if (swap_hdr && !hdr_rp) { TargetKey k; k.color[0] = (u16)VK_FORMAT_A2B10G10R10_UNORM_PACK32; hdr_rp = render_pass(k); } // the same pass the overlay pipelines are made for
    for (auto f : swap_fbs) vkDestroyFramebuffer(vk.dev, f, nullptr); for (auto v : swap_views) vkDestroyImageView(vk.dev, v, nullptr); swap_fbs.clear(); swap_views.clear();
    for (VkImage im : swap_images) { VkImageViewCreateInfo vc{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO }; vc.image = im; vc.viewType = VK_IMAGE_VIEW_TYPE_2D; vc.format = format; vc.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }; VkImageView v; VKC(vkCreateImageView(vk.dev, &vc, nullptr, &v)); swap_views.push_back(v);
        VkFramebufferCreateInfo fc{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO }; fc.renderPass = swap_hdr ? hdr_rp : over_rp; fc.attachmentCount = 1; fc.pAttachments = &v; fc.width = swap_w; fc.height = swap_h; fc.layers = 1; VkFramebuffer fb; VKC(vkCreateFramebuffer(vk.dev, &fc, nullptr, &fb)); swap_fbs.push_back(fb); }
    page_drop();
    VkSemaphoreCreateInfo si{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO }; while (sem_render.size() < n) { VkSemaphore s; VKC(vkCreateSemaphore(vk.dev, &si, nullptr, &s)); sem_render.push_back(s); }
    if (pace_on()) { std::lock_guard g(show_lock); fetch = true; }
}

// ---- recorder
static void record_draws(VkCommandBuffer cb, Batch& b) {
    u32 pass_index = 0, draws_seen = 0, pass_draws = 0; auto mark = [&](u64 what) { if (b.marks.size() < MARKS - 2) { vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, b.times, 2 + (u32)b.marks.size()); b.marks.push_back(what); } }; if (marks_on) mark(0); // uploads and vertices
    VkPipeline pipe = VK_NULL_HANDLE; VkDescriptorSet tex = VK_NULL_HANDLE; u32 vs = ~0u, fs = ~0u; DrawState s; bool fresh = true; u32 ix_kind = 0, pass_w = 0, pass_h = 0; float vz0 = -1, vz1 = -1; bool in_pass = false;
    for (const Cmd& c : b.cmds) switch (c.type) {
    case Cmd::PASS: {
        const PassBegin& p = b.passes[c.index]; VkRenderPassBeginInfo bi{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO }; bi.renderPass = p.rp; bi.framebuffer = p.fb; bi.renderArea = { { 0, 0 }, { p.w, p.h } };
        vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE); in_pass = true; pass_index = c.index; pass_draws = draws_seen; pass_w = p.w; pass_h = p.h; vz0 = -1; break; }
    case Cmd::END: vkCmdEndRenderPass(cb); in_pass = false; if (marks_on) mark(1ull << 63 | (u64)(draws_seen - pass_draws) << 16 | pass_index); break;
    case Cmd::FN: b.fns[c.index](cb); if (marks_on && !in_pass) mark(1ull << 62 | c.index); pipe = VK_NULL_HANDLE; tex = VK_NULL_HANDLE; vs = ~0u; fresh = true; vz0 = -1; break; // may have bound its own state
    case Cmd::QUERY: vkCmdBeginQuery(cb, b.queries, c.index, vk.feat.occlusionQueryPrecise ? VK_QUERY_CONTROL_PRECISE_BIT : 0); break;
    case Cmd::QUERY_END: vkCmdEndQuery(cb, b.queries, c.index); break;
    case Cmd::DRAW: {
        const DrawCmd& d = b.draws[c.index]; const DrawState& n = d.s; draws_seen++;
        VkPipeline p = d.pipe->ready.load(std::memory_order_acquire) ? d.pipe->p.load() : pipeline_wait(d.pipe); if (!p) break;
        if (p != pipe) { vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); pipe = p; }
        if (d.vs_off != vs || d.fs_off != fs) { u32 dyn[2] = { vs = d.vs_off, fs = d.fs_off }; vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_layout, SET_STATE, 1, &state_set, 2, dyn); }
        if (d.tex && d.tex != tex) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_layout, SET_TEX, 1, &(tex = d.tex), 0, nullptr);
        auto differs = [&](auto& x, auto& y) { return fresh || memcmp(&x, &y, sizeof x); };
        if (n.z_min != vz0 || n.z_max != vz1) { VkViewport v{ 0, 0, (float)pass_w, (float)pass_h, vz0 = n.z_min, vz1 = n.z_max }; vkCmdSetViewport(cb, 0, 1, &v); }
        if (differs(n.scissor, s.scissor)) vkCmdSetScissor(cb, 0, 1, &n.scissor);
        if (fresh || n.bias_const != s.bias_const || n.bias_slope != s.bias_slope) vkCmdSetDepthBias(cb, n.bias_const, 0, n.bias_slope);
        if (differs(n.blend, s.blend)) vkCmdSetBlendConstants(cb, n.blend);
        if (vk.feat.depthBounds && (fresh || n.bounds_min != s.bounds_min || n.bounds_max != s.bounds_max)) vkCmdSetDepthBounds(cb, n.bounds_min, n.bounds_max);
        if (fresh || n.line_width != s.line_width) vkCmdSetLineWidth(cb, n.line_width);
        static const VkStencilFaceFlagBits face[2] = { VK_STENCIL_FACE_FRONT_BIT, VK_STENCIL_FACE_BACK_BIT };
        for (int k = 0; k < 2; k++) {
            if (fresh || n.st_cmp_mask[k] != s.st_cmp_mask[k]) vkCmdSetStencilCompareMask(cb, face[k], n.st_cmp_mask[k]);
            if (fresh || n.st_write_mask[k] != s.st_write_mask[k]) vkCmdSetStencilWriteMask(cb, face[k], n.st_write_mask[k]);
            if (fresh || n.st_ref[k] != s.st_ref[k]) vkCmdSetStencilReference(cb, face[k], n.st_ref[k]);
            if (vk.eds && (fresh || n.st_fail[k] != s.st_fail[k] || n.st_zfail[k] != s.st_zfail[k] || n.st_pass[k] != s.st_pass[k] || n.st_func[k] != s.st_func[k]))
                vk.SetStencilOp(cb, face[k], (VkStencilOp)n.st_fail[k], (VkStencilOp)n.st_pass[k], (VkStencilOp)n.st_zfail[k], (VkCompareOp)n.st_func[k]);
        }
        if (vk.eds) {
            if (fresh || n.cull != s.cull) vk.SetCullMode(cb, n.cull);
            if (fresh || n.front != s.front) vk.SetFrontFace(cb, (VkFrontFace)n.front);
            if (fresh || n.topology != s.topology) vk.SetPrimitiveTopology(cb, (VkPrimitiveTopology)n.topology);
            if (fresh || n.depth_test != s.depth_test) vk.SetDepthTestEnable(cb, n.depth_test);
            if (fresh || n.depth_write != s.depth_write) vk.SetDepthWriteEnable(cb, n.depth_write);
            if (fresh || n.depth_func != s.depth_func) vk.SetDepthCompareOp(cb, (VkCompareOp)n.depth_func);
            if (fresh || n.bounds_test != s.bounds_test) vk.SetDepthBoundsTestEnable(cb, n.bounds_test);
            if (fresh || n.stencil_test != s.stencil_test) vk.SetStencilTestEnable(cb, n.stencil_test);
        }
        s = n; if (fresh) ix_kind = 0; fresh = false;
        if (!d.index) vkCmdDraw(cb, d.count, 1, d.first, 0);
        else { if (ix_kind != d.index) { vkCmdBindIndexBuffer(cb, ring.b, 0, d.index == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32); ix_kind = d.index; } vkCmdDrawIndexed(cb, d.count, 1, d.index_off / d.index, 0, 0); }
        break; }
    }
    if (in_pass) kz_fatal(nullptr, "gpu: batch ends inside a render pass");
}
static void show(u32 image, bool theirs = false) { // theirs: from the shower, which leaves what follows from a failure to the recorder
    VkPresentInfoKHR p{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR }; p.waitSemaphoreCount = 1; p.pWaitSemaphores = &sem_render[image]; p.swapchainCount = 1; p.pSwapchains = &swap; p.pImageIndices = &image;
    const u64 shown_at = gcm_time_ns(); VkResult r; { std::lock_guard h(queue_lock); const InDriver in; if (display_dead(16)) { static u32 away = window_away; while (display_dead(16) && window_away == away) Sleep(1); } /* tests */ const u64 t0 = gcm_time_ns(); r = vkQueuePresentKHR(vk.queue, &p); pace_note(6, gcm_time_ns() - t0); } if (const u64 took = gcm_time_ns() - shown_at; took > 3000000) { timeline("present", (u32)r, (u32)took); static u32 n; if (++n <= 20 || n % 100 == 0) kz_log("display: showing a frame took %.1f ms (%u, window %s)", took / 1e6, n, window_front() ? "in front" : "not in front"); } if (static const bool lat = getenv("KZ_LATENCY") != nullptr; lat) { LARGE_INTEGER q; QueryPerformanceCounter(&q); kz_log("lat present %lld", q.QuadPart); } /* KZ_LATENCY: when each frame went to the screen */ if (theirs && r < 0 && r != VK_ERROR_OUT_OF_DATE_KHR && r != VK_ERROR_SURFACE_LOST_KHR && r != VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) VKC(r); else if (theirs) { if (r == VK_ERROR_SURFACE_LOST_KHR || r == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) { std::lock_guard g(show_lock); fetch = false; rebuild = true; lost |= r == VK_ERROR_SURFACE_LOST_KHR; } else if (r >= 0) surface_lost_in_a_row = 0; } else if (r == VK_ERROR_SURFACE_LOST_KHR) surface_again(); else if (r == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) swap_again = true; else if (r < 0 && r != VK_ERROR_OUT_OF_DATE_KHR) VKC(r); else if (r >= 0) { surface_lost_in_a_row = 0; if (r == VK_SUCCESS) early_acquire(); }
}
// A picture that is not done after 3 s: what the GPU has of each batch. Each writes the time when the GPU begins with it and when it is through; an old time means that it has not come to it. The first one not through that was
// never begun: the GPU waits for something (the display); begun: it is stuck in this one's work.
static void stuck_told(const Batch& s) {
    kz_log("gpu: a picture is not done after 3 s: batch %llu, %u passes, %u draws, window %s", (unsigned long long)s.id, (u32)s.passes.size(), (u32)s.draws.size(), window_front() ? "in front" : "not in front");
    const u64 from = finished + 1; u32 told = 0; for (u64 id = from; id < from + BATCHES && told < 6; id++) { const Batch& b = batches[id % BATCHES]; if (b.id != id || !b.submitted.load() || vkGetFenceStatus(vk.dev, b.fence) == VK_SUCCESS) continue; told++; u64 t0 = 0, t1 = 0;
        const bool h0 = vkGetQueryPoolResults(vk.dev, b.times, 0, 1, 8, &t0, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t0 != b.began, h1 = vkGetQueryPoolResults(vk.dev, b.times, 1, 1, 8, &t1, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t1 != b.ended;
        kz_log("gpu:   batch %llu, %u passes%s: %s", (unsigned long long)id, (u32)b.passes.size(), b.present.src ? ", shown" : "", !h0 ? "not begun, the GPU waits" : h1 ? "through, but its end was not told" : "begun and not through, the GPU is stuck in it"); }
}
static bool in_front() { static const bool test = getenv("KZ_DISPLAY_DEAD") != nullptr; return test || window_front(); }
static void swap_make() { // the shower: what the recorder asked for, or what a failure needs
    static const int slow = [] { const char* e = getenv("KZ_SWAP_SLOW"); return e ? atoi(e) : 0; }(); // tests: ms for which the old images still lie there; below 0: as until 1.0.7, when the recorder could take one of them
    bool l; { std::lock_guard g(show_lock); rebuild = false; making = true; l = lost; lost = false; fetch = false; hdr_asked = asked.hdr; if (slow < 0) making = false; } if (slow) Sleep((DWORD)std::abs(slow)); const u64 t0 = gcm_time_ns(); const bool after = failed;
    { const InDriver in; if (l) surface_again(); swap_create(); } failed = false; if (after) kz_log("display: the new swapchain is there after %.1f ms", (gcm_time_ns() - t0) / 1e6);
    const bool none = !swap; { std::lock_guard g(show_lock); making = false; dark = !none && !(swap_w && swap_h); if (none) rebuild = true; } show_cv.notify_all(); if (none) Sleep(5); // the surface was lost again
}
static void shower_main() {
    is_shower = true; SetThreadDescription(GetCurrentThread(), L"gpu shower"); SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL); 
#ifdef _WIN32
    static const u64 spin = cpu_count() >= 12 ? 500000 : 150000; // ns; it sleeps nearly all the time
#else
    static const u64 spin = 100000;                              // a sleep ends on time there, and the Deck's processor has little to spare
#endif
    const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    for (;;) {
        auto wanted = [] { return fetch && free_images.empty(); }; // two ahead, or more images, gained nothing
        ToShow s; bool ask = false, make = false; { std::unique_lock g(show_lock); show_busy = false; show_cv.notify_all(); show_cv.wait(g, [&] { return show_quit || !to_show.empty() || (rebuild && !held) || wanted(); }); if (to_show.empty() && show_quit) { shower_gone = true; g.unlock(); show_cv.notify_all(); return; } show_busy = true; if (to_show.empty()) ask = true; else { s = to_show.front(); to_show.pop_front(); } make = ask && rebuild && !held; }
        if (make) { swap_make(); continue; }
        if (ask) {
            auto failed_with = [&](VkResult r) { if (r != VK_ERROR_OUT_OF_DATE_KHR && r != VK_ERROR_SURFACE_LOST_KHR && r != VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) VKC(r); std::lock_guard g(show_lock); fetch = false; rebuild = true; lost |= r == VK_ERROR_SURFACE_LOST_KHR; };
#ifndef _WIN32
            auto nap = [&] { std::unique_lock g(show_lock); show_cv.wait_for(g, std::chrono::milliseconds(1), [] { return show_quit || !to_show.empty() || rebuild || !fetch; }); };
#else
            auto nap = [&] { LARGE_INTEGER t; t.QuadPart = -1500; if (timer && SetWaitableTimer(timer, &t, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, INFINITE); else Sleep(1); }; // 0.15 ms
#endif
            if (by_semaphore) {
                const VkSemaphore x = sem_acquire[acquire_at % (BATCHES + 1)]; u32 image = ~0u; VkResult r; { const InDriver in; r = vkAcquireNextImageKHR(vk.dev, swap, 0, x, VK_NULL_HANDLE, &image); }
                if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) { acquire_at++; std::lock_guard g(show_lock); free_images.push_back({ image, VK_NULL_HANDLE, 0, x }); } else if (r == VK_TIMEOUT || r == VK_NOT_READY) nap(); else failed_with(r);
                continue; }
            static const bool never = getenv("KZ_FENCE_NEVER") != nullptr; static bool one_came = false; Free f{ ~0u, VK_NULL_HANDLE, 0 }; { std::lock_guard g(show_lock); if (!asked_images.empty()) f = asked_images.front(); else if (!spare_fences.empty()) { f.came = spare_fences.back(); spare_fences.pop_back(); } }
            if (f.asked) { // asked for: is it free yet?
                static const u64 stuck = [] { const char* e = getenv("KZ_ACQUIRE_STUCK"); return e ? strtoull(e, nullptr, 10) : ~0ull; }(); static u64 asked_n = 0, asked_last = 0; if (f.asked != asked_last) { asked_last = f.asked; asked_n++; } // tests: the display never gives this one back
                const VkResult r = asked_n == stuck || display_dead(2) || never ? VK_NOT_READY : vkGetFenceStatus(vk.dev, f.came); if (r == VK_SUCCESS) { one_came = true; in_a_row_told = false; if (in_a_row && gcm_time_ns() - dry_at > 10000000000ull) { dry = 0; in_a_row = 0; kz_log("display: images have come back for 10 s"); if (left_alone.size() > 4) { const InDriver in; for (auto x : left_alone) vkDestroySwapchainKHR(vk.dev, x, nullptr); left_alone.clear(); } } std::lock_guard g(show_lock); asked_images.pop_front(); free_images.push_back(f); continue; } if (r < 0) VKC(r);
                if (!one_came && gcm_time_ns() - f.asked > 500000000ull) { by_semaphore = failed = true; kz_log("display: this driver does not say when an image is free (no fence for the first one): the GPU waits for it instead"); std::lock_guard g(show_lock); fetch = false; rebuild = true; continue; } // failed: the old swapchain is left alone
                static bool front_then; if (const u64 for_ = gcm_time_ns() - f.asked; for_ > (in_a_row < 5 ? 1000000000ull : 10000000000ull) && (in_a_row < 10 || front_then != in_front())) { // each leaves the images of one behind: ten, then only when the window comes to the front or leaves it (a screen that is off for hours)
                    in_a_row++; in_a_row_told = true; front_then = in_front(); static u32 n; const bool front = in_front(); if (front) { careful = true; dry++; } dry_at = gcm_time_ns(); if (++n <= 20 || n % 100 == 0) kz_log("display: it did not give an image back within %.0f s (%u, window %s): a new swapchain%s", for_ / 1e9, n, front ? "in front" : "not in front", front && dry > 1 && dry <= 5 ? ", and the window goes away and comes back" : "");
                    if (front && dry > 1 && dry <= 5) window_leave(); failed = true; std::lock_guard g(show_lock); fetch = false; rebuild = true; continue; }
                nap(); continue; }
            if (!f.came) { VkFenceCreateInfo fi{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; VKC(vkCreateFence(vk.dev, &fi, nullptr, &f.came)); } else VKC(vkResetFences(vk.dev, 1, &f.came));
            VkResult r; { const InDriver in; r = vkAcquireNextImageKHR(vk.dev, swap, 0, VK_NULL_HANDLE, f.came, &f.image); } f.asked = gcm_time_ns();
            { std::lock_guard g(show_lock); if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) { asked_images.push_back(f); continue; } spare_fences.push_back(f.came); }
            if (r == VK_TIMEOUT || r == VK_NOT_READY) nap();
            else failed_with(r);
            continue; }
        for (u32 n = 1;; n++) { const VkResult r = vkWaitForFences(vk.dev, 1, &s.b->fence, VK_TRUE, 1000000000ull); if (r == VK_SUCCESS) break; if (r < 0) VKC(r); if (n == 3) stuck_told(*s.b); if (n == 10) kz_fatal(nullptr, "vulkan: the GPU did not finish a picture in 10 s"); }
        s.b->shown = true; s.b->shown.notify_all(); // its fence may be used again
        const u64 ready = gcm_time_ns(), due = pace_due(s.world, ready); pace_note(4, s.world);
        for (u64 now; (now = gcm_time_ns()) < due;) { const u64 left = due - now; if (left > spin + 100000 && timer) { LARGE_INTEGER t; t.QuadPart = -(LONGLONG)((left - spin) / 100); if (SetWaitableTimer(timer, &t, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, INFINITE); } else _mm_pause(); }
        const u64 at = gcm_time_ns(); pace_note(5, at - ready); counter_shown(at); show(s.image, true);
    }
}
static void record(Batch& b) {
    { Slow t("chores", 0); chores_run(b); chores_wait(b); } auto* parts = new Slow("uploads recorded", (u32)b.uploads.size());
    VKC(vkResetCommandPool(vk.dev, b.pool, 0)); VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VkCommandBuffer cb = b.pre_cb; VKC(vkBeginCommandBuffer(cb, &bi)); if (b.query_count) vkCmdResetQueryPool(cb, b.queries, 0, b.query_count); vkCmdResetQueryPool(cb, b.times, 0, marks_on ? MARKS : 2); b.marks.clear(); vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, b.times, 0);
    // Uploads run beside the pixels of earlier batches. Waiting for those at the start of every batch, 18 times a frame, left the GPU without work for a fifth of its time; what is
    // written here is not in use any more, except where marked.
    if (!b.uploads.empty()) {
        static std::vector<VkImageMemoryBarrier> in, out; in.clear(); out.clear(); bool waits = false;
        for (auto& u : b.uploads) {
            VkImageMemoryBarrier m{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER }; m.srcQueueFamilyIndex = m.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; m.image = u.i; m.subresourceRange = { u.aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
            m.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; m.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; m.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; in.push_back(m); waits |= u.waits; // all of it is written
            m.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; m.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; m.oldLayout = m.newLayout; m.newLayout = u.to; out.push_back(m);
        }
        vkCmdPipelineBarrier(cb, waits ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, (u32)in.size(), in.data());
        for (auto& u : b.uploads) vkCmdCopyBufferToImage(cb, ring.b, u.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, u.count, &b.regions[u.first]);
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 0, nullptr, 0, nullptr, (u32)out.size(), out.data());
    }
    if (!b.pre.empty() || (b.vring_end != b.vring_begin && !vring_there)) {
        VkMemoryBarrier m{ VK_STRUCTURE_TYPE_MEMORY_BARRIER }; m.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; m.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        if (b.pre_waits) vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &m, 0, nullptr, 0, nullptr);
        for (auto& f : b.pre) f(cb);
        stat_vring_bytes += b.vring_end - b.vring_begin;
        if (!vring_there) for (u64 at = b.vring_begin; at < b.vring_end;) { u64 o = at % VRING_SIZE, n = std::min(b.vring_end - at, VRING_SIZE - o); VkBufferCopy c{ o, vmem_ring_base + o, n }; vkCmdCopyBuffer(cb, vstage.b, vmem.b, 1, &c); at += n; }
        m.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 1, &m, 0, nullptr, 0, nullptr);
    }
    VKC(vkEndCommandBuffer(cb)); delete parts; cb = b.cb; VKC(vkBeginCommandBuffer(cb, &bi)); { Slow t("draws recorded", (u32)b.draws.size()); record_draws(cb, b); }
    VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO }; VkCommandBuffer cbs[2] = { b.pre_cb, b.cb }; si.commandBufferCount = 2; si.pCommandBuffers = cbs; u32 image = ~0u; VkSemaphore acquire = VK_NULL_HANDLE;
    if (b.present.src && surface) {
        static u32 shown; u32 want = win_size; if (pace_on()) {
            const bool free = port_settings().fps == -1, again = swap_again.exchange(false); { std::lock_guard g(show_lock); if (!asked.any || again || asked.size != want || asked.hdr != b.present.hdr || asked.free != free) { asked = { want, b.present.hdr, free, true }; rebuild = true; dry_now = in_a_row_told; show_cv.notify_all(); } }
            if (!shower.joinable()) shower = std::thread(shower_main);
        } else if (!swap || want != shown || swap_again.exchange(false) || b.present.hdr != hdr_asked || present_free != (k3vr::enabled || port_settings().fps == -1)) { hdr_asked = b.present.hdr; swap_create(); shown = want; }
        if (swap_w && swap_h && early_image.image != ~0u) { image = early_image.image; acquire = early_image.ready; early_image.image = ~0u; }
        else if (pace_on() || (swap_w && swap_h)) {
            static const u64 patience = [] { const char* e = getenv("KZ_ACQUIRE_WAIT"); return e ? (u64)(atof(e) * 1e6) : 250000000ull; }(); const u64 asked = gcm_time_ns(); VkResult r = next_image(patience, &acquire, &image); pace_note(8, gcm_time_ns() - asked); if (const u64 took = gcm_time_ns() - asked; took > (pace_on() ? 12000000u : 3000000u)) { timeline("acquire", (u32)r, (u32)took); static u32 n; if (++n <= 20 || n % 100 == 0) kz_log("display: %.1f ms for a free image (%u, result %d, window %s)", took / 1e6, n, r, window_front() ? "in front" : "not in front"); }
            if (pace_on() ? r != VK_SUCCESS : r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) { shown = ~0u; image = ~0u; } else if (r == VK_ERROR_SURFACE_LOST_KHR) { surface_again(); image = ~0u; } else if (r == VK_TIMEOUT || r == VK_NOT_READY) image = ~0u; else if (r < 0) VKC(r);
        }
    }
    const bool toXR = k3vr::copyScene(cb,b.present);
    if (image != ~0u) {
        VkImage t = swap_images[image]; VkImageMemoryBarrier m{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER }; m.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; m.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; m.srcQueueFamilyIndex = m.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; m.image = t; m.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &m);
        VkClearColorValue black{}; vkCmdClearColorImage(cb, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &m.subresourceRange); m.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; m.oldLayout = m.newLayout; vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &m);
        auto& r = b.present.rect; const int stereo = b.present.stereo; const bool twin = b.present.twin; const float eye_h = twin ? r.extent.height * 720.f / 1472 : (float)r.extent.height, eye_w = twin ? eye_h * picture_shape() : (float)r.extent.width; // the game's 3D: each eye is squeezed to half its width
        float k = std::min((float)swap_w / eye_w, (float)swap_h / eye_h); s32 w = (s32)(eye_w * k + .5f), h = (s32)(eye_h * k + .5f), x = ((s32)swap_w - w) / 2, y = ((s32)swap_h - h) / 2; // keep the picture's shape
        VkImageBlit bl{}; bl.srcSubresource = bl.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; bl.srcOffsets[0] = { r.offset.x, r.offset.y, 0 }; bl.srcOffsets[1] = { (s32)(r.offset.x + r.extent.width), (s32)(r.offset.y + r.extent.height), 1 }; bl.dstOffsets[0] = { x, y, 0 }; bl.dstOffsets[1] = { std::min(x + w, (s32)swap_w), std::min(y + h, (s32)swap_h), 1 };
        VkImageBlit eyes[4]{ bl, bl, bl, bl }; VkRect2D eye_at[2]{ { { x, y }, { (u32)w, (u32)h } }, {} }; const u32 eye_n = stereo ? 2 : 1; u32 blits = eye_n; // stereo 1: left eye in the left half, right eye in the right one; 2: left eye above. A picture that is the same for both goes there twice
        if (twin) for (u32 e = 0; e < 2; e++) { eyes[e].srcOffsets[0].y = r.offset.y + (s32)std::lround(r.extent.height * (e ? 750.f : 0.f) / 1472); eyes[e].srcOffsets[1].y = r.offset.y + (s32)std::lround(r.extent.height * (e ? 1470.f : 720.f) / 1472); }
        if (stereo) for (u32 e = 0; e < 2; e++) { const s32 x0 = stereo == 1 && e ? x + w / 2 : x, x1 = stereo == 1 && !e ? x + w / 2 : std::min(x + w, (s32)swap_w), y0 = stereo == 2 && e ? y + h / 2 : y, y1 = stereo == 2 && !e ? y + h / 2 : std::min(y + h, (s32)swap_h);
            eyes[e].dstOffsets[0] = { x0, y0, 0 }; eyes[e].dstOffsets[1] = { x1, y1, 1 }; eye_at[e] = { { x0, y0 }, { (u32)(x1 - x0), (u32)(y1 - y0) } }; }
        if (stereo && twin) { // The game draws both eyes beside each other in one picture, and where they meet its half-size light mixes the two: a yellow line in the left eye's last columns or the right one's first. Two of the 640 show the column next to them
            const s32 cut = std::max(1, (s32)std::lround(r.extent.width * 2.f / 640));
            for (u32 e = 0; e < 2; e++) { VkImageBlit& a = eyes[e], & c = eyes[2 + e]; const s32 left = a.dstOffsets[0].x, right = a.dstOffsets[1].x, n = std::max(1, (s32)std::lround((right - left) * (float)cut / r.extent.width)); if (right - left <= n) break; c = a; const u32 out = e ? 0 : 1, in = 1 - out; const s32 way = e ? 1 : -1; // out: the end that is cut off
                a.srcOffsets[out].x += way * cut; a.dstOffsets[out].x += way * n; c.srcOffsets[in].x = a.srcOffsets[out].x + way; c.srcOffsets[out].x = a.srcOffsets[out].x; c.dstOffsets[in].x = a.dstOffsets[out].x; blits = 3 + e; } }
        const bool hdr = swap_hdr && b.present.hdr && image < swap_fbs.size(), colours = b.present.colours != 1 && image < swap_fbs.size(); if (!hdr && !swap_hdr && !colours) { const bool read = b.present.read; // the screen stopped taking HDR after this frame was made: its picture is laid out for hdr.frag
            auto turn = [&](VkImageLayout from, VkImageLayout l, VkPipelineStageFlags s0, VkPipelineStageFlags s1, VkAccessFlags to) { VkImageMemoryBarrier q{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER }; q.srcQueueFamilyIndex = q.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; q.image = b.present.src->i; q.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS }; q.oldLayout = from; q.newLayout = l; q.dstAccessMask = to; vkCmdPipelineBarrier(cb, s0, s1, 0, 0, nullptr, 0, nullptr, 1, &q); };
            if (read) turn(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            vkCmdBlitImage(cb, b.present.src->i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, blits, eyes, VK_FILTER_LINEAR);
            if (read) turn(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT); } /* an HDR image that gets no HDR picture stays black for that one frame */ present_height = (u32)h;
        struct Laid { VkDescriptorSet set; s32 x, y, w, h, sx, sy; float fade; s32 cx0, cy0, cx1, cy1; }; static thread_local std::vector<Laid> over; over.clear(); const s32 margin = std::max(4, h * 3 / 100); // drawn over the picture, one to one
        auto add = [&](const Image* o, VkDescriptorSet set, s32 ox, s32 oy) { if (o && image < swap_fbs.size() && o->w + 8 < (u32)w && o->h + 8 < (u32)h) over.push_back({ set, ox, oy, (s32)o->w, (s32)o->h, 0, 0, 0, x, y, x + w, y + h }); };
        if (const Image* o = b.present.overlay) add(o, b.present.overlay_set, x + w - margin - (s32)o->w, y + (in_match && o->h + h * 18 / 100 < (u32)h ? h * 175 / 1000 : margin)); // the FPS counter, top right
        if (const Image* o = b.present.mark[0]) add(o, b.present.mark_set[0], x + (w - (s32)o->w) / 2, y + margin / 3); // wip_text.cpp: top middle
        if (const Image* o = b.present.mark[1]) add(o, b.present.mark_set[1], x + margin / 2, y + h - margin / 3 - (s32)o->h); // and bottom left
        if (!b.present.over.empty() && image < swap_fbs.size()) { // trophies.cpp: icons on the menus' page, and the pop-up below the counter (in a match below the score as well)
            const float pk = std::min(w / 1280.f, h / 720.f), px = x + (w - 1280 * pk) / 2, py = y + (h - 720 * pk) / 2; auto near_ = [](float v) { return (s32)std::lround(v); }; const s32 top = over.empty() || !b.present.overlay ? (in_match ? h * 175 / 1000 : margin) : over[0].y - y + over[0].h + margin / 2;
            for (auto& o : b.present.over) if (o.page) over.push_back({ o.set, near_(px + o.x * pk), near_(py + o.y * pk), (s32)o.w, (s32)o.h, o.sx, o.sy, o.fade, near_(px + o.cx0 * pk), near_(py + o.cy0 * pk), near_(px + o.cx1 * pk), near_(py + o.cy1 * pk) });
                else over.push_back({ o.set, x + w - margin - (s32)o.w + near_(o.x), y + top, (s32)o.w, (s32)o.h, o.sx, o.sy, o.fade, x, y, x + w, y + h }); }
        auto to = [&](VkImage i, VkImageLayout from, VkImageLayout l, VkPipelineStageFlags s0, VkAccessFlags a0, VkPipelineStageFlags s1, VkAccessFlags a1) { m.image = i; m.oldLayout = from; m.newLayout = l; m.srcAccessMask = a0; m.dstAccessMask = a1; vkCmdPipelineBarrier(cb, s0, s1, 0, 0, nullptr, 0, nullptr, 1, &m); };
        constexpr VkPipelineStageFlags S_COPY = VK_PIPELINE_STAGE_TRANSFER_BIT, S_DRAW = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, S_READ = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, S_END = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT; constexpr VkAccessFlags A_DRAW = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        constexpr VkImageLayout L_DST = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, L_DRAW = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, L_READ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, L_SHOW = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        auto begin = [&](VkRenderPass rp, VkFramebuffer fb) { VkRenderPassBeginInfo bi{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO }; bi.renderPass = rp; bi.framebuffer = fb; bi.renderArea = { { 0, 0 }, { swap_w, swap_h } }; vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE); };
        auto lay = [&] { vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, b.present.overlay_pipe);
            for (u32 eye = 0; eye < eye_n; eye++) for (const Laid& v : over) { // inside of its clip, the picture and the window only
                const s32 x0 = std::max({ v.cx0, v.x, x, 0 }), y0 = std::max({ v.cy0, v.y, y, 0 }), x1 = std::min({ v.cx1, v.x + v.w, x + w, (s32)swap_w }), y1 = std::min({ v.cy1, v.y + v.h, y + h, (s32)swap_h }); if (x1 <= x0 || y1 <= y0) continue;
                if (stereo) { // the same, squeezed into the eye's half: two of its texels to one of the screen's (overlay.frag)
                    const VkRect2D& q = eye_at[eye]; const s32 dx = stereo == 1 ? 2 : 1, dy = stereo == 2 ? 2 : 1, ex = q.offset.x, ey = q.offset.y, a0 = ex + (x0 - x) / dx, b0 = ey + (y0 - y) / dy, a1 = std::min(ex + (x1 - x + dx - 1) / dx, ex + (s32)q.extent.width), b1 = std::min(ey + (y1 - y + dy - 1) / dy, ey + (s32)q.extent.height); if (a1 <= a0 || b1 <= b0) continue;
                    VkViewport vp{ (float)a0, (float)b0, (float)(a1 - a0), (float)(b1 - b0), 0, 1 }; VkRect2D sc{ { a0, b0 }, { (u32)(a1 - a0), (u32)(b1 - b0) } }; vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &sc); vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_layout, SET_TEX, 1, &v.set, 0, nullptr);
                    UtilPush push; push.ax = dx; push.ay = dy; push.color[0] = (float)(dx * ex - x + v.x - v.sx); push.color[1] = (float)(dy * ey - y + v.y - v.sy); push.color[2] = v.fade; vkCmdPushConstants(cb, pipe_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push); vkCmdDraw(cb, 3, 1, 0, 0); continue; }
                VkViewport vp{ (float)x0, (float)y0, (float)(x1 - x0), (float)(y1 - y0), 0, 1 }; VkRect2D sc{ { x0, y0 }, { (u32)(x1 - x0), (u32)(y1 - y0) } }; vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &sc);
                vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_layout, SET_TEX, 1, &v.set, 0, nullptr);
                UtilPush push; push.color[0] = (float)(v.x - v.sx); push.color[1] = (float)(v.y - v.sy); push.color[2] = v.fade; vkCmdPushConstants(cb, pipe_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push); vkCmdDraw(cb, 3, 1, 0, 0);
            } };
        auto coloured = [&](bool alpha) { // SATURATION: what the copy would have put there, drawn with glsl/saturation.frag
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, b.present.colours_pipe); vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_layout, SET_TEX, 1, &b.present.hdr_set, 0, nullptr);
            for (u32 i = 0; i < blits; i++) { const VkOffset3D* s = eyes[i].srcOffsets, * d = eyes[i].dstOffsets; const s32 x0 = std::max(d[0].x, 0), y0 = std::max(d[0].y, 0), x1 = std::min(d[1].x, (s32)swap_w), y1 = std::min(d[1].y, (s32)swap_h); if (x1 <= x0 || y1 <= y0) continue;
                VkViewport vp{ (float)x0, (float)y0, (float)(x1 - x0), (float)(y1 - y0), 0, 1 }; VkRect2D sc{ { x0, y0 }, { (u32)(x1 - x0), (u32)(y1 - y0) } }; vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &sc);
                struct { s32 at[2], size[2]; float src[4], how[4]; } push{ { d[0].x, d[0].y }, { d[1].x - d[0].x, d[1].y - d[0].y }, { (float)s[0].x, (float)s[0].y, (float)(s[1].x - s[0].x), (float)(s[1].y - s[0].y) }, { b.present.colours, alpha ? 1.f : 0.f, 0, 0 } }; vkCmdPushConstants(cb, pipe_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push); vkCmdDraw(cb, 3, 1, 0, 0); } };
        if (hdr) { // the picture drawn onto the screen with glsl/hdr.frag; with something over it, both are put together on `page` first, whose alpha then says for the lot what is HUD
            if (hdr_metadata && hdr_told != b.present.peak) { hdr_told = b.present.peak; VkHdrMetadataEXT d{ VK_STRUCTURE_TYPE_HDR_METADATA_EXT }; d.displayPrimaryRed = { .708f, .292f }; d.displayPrimaryGreen = { .170f, .797f }; d.displayPrimaryBlue = { .131f, .046f }; d.whitePoint = { .3127f, .3290f }; d.maxLuminance = d.maxContentLightLevel = b.present.peak; d.maxFrameAverageLightLevel = b.present.white; hdr_metadata(vk.dev, 1, &swap, &d); }
            VkDescriptorSet from = b.present.hdr_set; s32 px = x, py = y, pw = w, ph = h; float sw = (float)r.extent.width, sh = (float)r.extent.height;
            if (b.present.hdr_page) { if (!page.i) page_make(); to(page.i, VK_IMAGE_LAYOUT_UNDEFINED, L_DST, S_READ, 0, S_COPY, VK_ACCESS_TRANSFER_WRITE_BIT); vkCmdClearColorImage(cb, page.i, L_DST, &black, 1, &m.subresourceRange); to(page.i, L_DST, L_DST, S_COPY, VK_ACCESS_TRANSFER_WRITE_BIT, S_COPY, VK_ACCESS_TRANSFER_WRITE_BIT);
                if (!colours) vkCmdBlitImage(cb, b.present.src->i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, page.i, L_DST, blits, eyes, VK_FILTER_LINEAR); to(page.i, L_DST, L_DRAW, S_COPY, VK_ACCESS_TRANSFER_WRITE_BIT, S_DRAW, A_DRAW); begin(over_rp, page.fb); if (colours) coloured(true); if (!over.empty()) lay(); vkCmdEndRenderPass(cb); to(page.i, L_DRAW, L_READ, S_DRAW, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, S_READ, VK_ACCESS_SHADER_READ_BIT);
                from = page.set; px = py = 0; pw = (s32)swap_w; ph = (s32)swap_h; sw = (float)swap_w; sh = (float)swap_h; }
            to(t, L_DST, L_DRAW, S_COPY, VK_ACCESS_TRANSFER_WRITE_BIT, S_DRAW, A_DRAW); begin(hdr_rp, swap_fbs[image]);
            const s32 x0 = std::max(x, 0), y0 = std::max(y, 0); const VkRect2D whole{ { x0, y0 }, { (u32)(std::min(x + w, (s32)swap_w) - x0), (u32)(std::min(y + h, (s32)swap_h) - y0) } }; VkViewport vp{ (float)px, (float)py, (float)pw, (float)ph, 0, 1 };
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, b.present.hdr_pipe); vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &whole); vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_layout, SET_TEX, 1, &from, 0, nullptr);
            struct { s32 at[2], size[2]; float src[4], light[4]; } push{ { px, py }, { pw, ph }, { sw, sh, b.present.hdr_page ? 1 : b.present.colours, 0 }, { b.present.white, b.present.peak / b.present.white, b.present.scene ? 1.f : 0.f, (float)(b.id % 64) } }; vkCmdPushConstants(cb, pipe_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push); vkCmdDraw(cb, 3, 1, 0, 0);
            vkCmdEndRenderPass(cb); to(t, L_DRAW, L_SHOW, S_DRAW, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, S_END, 0);
        } else if ((colours || !over.empty()) && !swap_hdr) { to(t, L_DST, L_DRAW, S_COPY, VK_ACCESS_TRANSFER_WRITE_BIT, S_DRAW, A_DRAW); begin(over_rp, swap_fbs[image]); if (colours) coloured(false); if (!over.empty()) lay(); vkCmdEndRenderPass(cb); to(t, L_DRAW, L_SHOW, S_DRAW, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, S_END, 0); }
        else to(t, L_DST, L_SHOW, S_COPY, VK_ACCESS_TRANSFER_WRITE_BIT, S_END, 0);
        if (screen_shot()) shot_copy(cb, t);
    }
    vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, b.times, 1); VKC(vkEndCommandBuffer(cb)); static const VkPipelineStageFlags at = VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (image != ~0u) { si.waitSemaphoreCount = acquire ? 1 : 0; si.signalSemaphoreCount = 1; si.pWaitSemaphores = &acquire; si.pWaitDstStageMask = &at; si.pSignalSemaphores = &sem_render[image]; }
    if (static const char* const e = getenv("KZ_GPU_WAITS"); e && image != ~0u && gcm_flips() >= strtoull(e, nullptr, 10)) { // tests: from this flip on the GPU waits for something that never comes, as for the display up to 1.0.5
        static VkSemaphore none; static const u64 one = 1; static VkTimelineSemaphoreSubmitInfo tl{ VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO }; static const VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        if (!none) { VkSemaphoreTypeCreateInfo ty{ VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO }; ty.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE; VkSemaphoreCreateInfo n{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &ty }; VKC(vkCreateSemaphore(vk.dev, &n, nullptr, &none)); kz_log("test: the GPU waits from here on"); }
        tl.waitSemaphoreValueCount = 1; tl.pWaitSemaphoreValues = &one; si.pNext = &tl; si.waitSemaphoreCount = 1; si.pWaitSemaphores = &none; si.pWaitDstStageMask = &all; }
    VKC(vkResetFences(vk.dev, 1, &b.fence)); { Slow t("queue submit", 0); const u64 t0 = gcm_time_ns(); std::lock_guard g(queue_lock); pace_note(7, gcm_time_ns() - t0); VKC(vkQueueSubmit(vk.queue, 1, &si, b.fence)); if(toXR) k3vr::publish(b.present); } if (screen_shot()) shot_write(b.present);
    if (static const bool log = getenv("KZ_PRESENT_LOG") != nullptr; log && image != ~0u) { LARGE_INTEGER q; QueryPerformanceCounter(&q); kz_log("present %lld", q.QuadPart); } // pacing measurements
    if (image != ~0u && !pace_on()) show(image);
    else if (image != ~0u) {
        b.shown = false; { std::lock_guard g(show_lock); held = false; to_show.push_back({ image, b.present.world, &b }); } show_cv.notify_all(); }
}
static void recorder_main() {
    SetThreadDescription(GetCurrentThread(), L"gpu recorder"); thread_critical(); thread_role('r');
    for (;;) {
        Batch* b; { std::unique_lock g(work_mutex); work_cv.wait(g, [] { return quit || !work.empty(); }); if (work.empty()) return; b = work.front(); work.pop_front(); }
        timeline("record", (u32)b->draws.size(), (u32)b->id); record(*b); timeline("submitted", (u32)b->passes.size(), (u32)b->id); { std::lock_guard g(work_mutex); b->submitted = true; } sent_cv.notify_all();
    }
}

// ---- start-up
static VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT s, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* d, void*) {
    // With the checks of shader reads (VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1) the layer takes every draw to read the whole vertex buffer: copies into parts that no draw reads any more look like mistakes.
    if (strstr(d->pMessage, "WRITE_AFTER_READ") && strstr(d->pMessage, "vkCmdCopyBuffer (")) return VK_FALSE;
    if (s & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) vk_errors++;
    static std::atomic<u32> shown; if (shown++ < 40) kz_log("vulkan %s: %s", s & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "ERROR" : "warning", d->pMessage);
    return VK_FALSE;
}
void vk_init(const InitOptions& o) {
    std::vector<const char*> ext, layers; u32 n = 0;
    bool caps2 = false; { u32 k = 0; vkEnumerateInstanceExtensionProperties(nullptr, &k, nullptr); std::vector<VkExtensionProperties> e(k); vkEnumerateInstanceExtensionProperties(nullptr, &k, e.data()); for (auto& x : e) { caps2 |= !strcmp(x.extensionName, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME); colour_spaces |= o.window && !strcmp(x.extensionName, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME); } }
    if (o.window) { std::atomic<bool> up{ false }; window_start(&up); up.wait(false); window_extensions(ext); if (caps2) ext.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME); if (colour_spaces) ext.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME); }
    if (o.validate) {
        vkEnumerateInstanceLayerProperties(&n, nullptr); std::vector<VkLayerProperties> l(n); vkEnumerateInstanceLayerProperties(&n, l.data()); bool have = false; for (auto& x : l) have |= !strcmp(x.layerName, "VK_LAYER_KHRONOS_validation");
        if (!have) kz_fatal(nullptr, "vulkan: validation was asked for, but the layer is not installed");
        layers.push_back("VK_LAYER_KHRONOS_validation"); ext.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    VkApplicationInfo ai{ VK_STRUCTURE_TYPE_APPLICATION_INFO }; ai.apiVersion = VK_API_VERSION_1_1; ai.pApplicationName = "kz2";
    if(o.window && k3vr::opt("K3VR",0) && !k3vr::initialize(ext,ai.apiVersion)) kz_log("K3VR: XR unavailable, desktop only");
    VkInstanceCreateInfo ii{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO }; ii.pApplicationInfo = &ai; ii.enabledExtensionCount = (u32)ext.size(); ii.ppEnabledExtensionNames = ext.data(); ii.enabledLayerCount = (u32)layers.size(); ii.ppEnabledLayerNames = layers.data();
    VkValidationFeatureEnableEXT on[] = { VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT }; VkValidationFeaturesEXT vf{ VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT }; vf.enabledValidationFeatureCount = 1; vf.pEnabledValidationFeatures = on; if (o.validate) ii.pNext = &vf;
    VKC(vkCreateInstance(&ii, nullptr, &vk.inst));
    if (o.validate) {
        VkDebugUtilsMessengerCreateInfoEXT m{ VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT }; m.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT; m.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT; m.pfnUserCallback = on_message;
        VKC(((PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(vk.inst, "vkCreateDebugUtilsMessengerEXT"))(vk.inst, &m, nullptr, &messenger));
    }
    if (o.window) surface_make();
    k3vr::choose();

    vkEnumeratePhysicalDevices(vk.inst, &n, nullptr); std::vector<VkPhysicalDevice> pd(n); vkEnumeratePhysicalDevices(vk.inst, &n, pd.data()); int best = -1;
    for (auto p : pd) {
        if(k3vr::target && p!=k3vr::target) continue;
        VkPhysicalDeviceProperties q; vkGetPhysicalDeviceProperties(p, &q); if (q.apiVersion < VK_API_VERSION_1_1) continue;
        u32 m = 0; vkGetPhysicalDeviceQueueFamilyProperties(p, &m, nullptr); std::vector<VkQueueFamilyProperties> f(m); vkGetPhysicalDeviceQueueFamilyProperties(p, &m, f.data());
        for (u32 i = 0; i < m; i++) { VkBool32 can = VK_TRUE; if (surface) vkGetPhysicalDeviceSurfaceSupportKHR(p, i, surface, &can); int score = q.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1; if (can && f[i].queueFlags & VK_QUEUE_GRAPHICS_BIT && score > best) { best = score; vk.phys = p; vk.family = i; vk.props = q; } }
    }
    if (best < 0) kz_fatal(nullptr, "no graphics card with Vulkan 1.1 or later was found");
    vkGetPhysicalDeviceMemoryProperties(vk.phys, &vk.mem); VkPhysicalDeviceFeatures have; vkGetPhysicalDeviceFeatures(vk.phys, &have); auto& f = vk.feat; f = {};
    if (!have.textureCompressionBC || !have.independentBlend) kz_fatal(nullptr, "%s lacks BC textures or independent blending", vk.props.deviceName);
    if (vk.props.limits.maxStorageBufferRange < MIRROR_SIZE + VRING_SIZE) kz_fatal(nullptr, "%s: storage buffers are limited to %u bytes", vk.props.deviceName, vk.props.limits.maxStorageBufferRange);
    f.textureCompressionBC = f.independentBlend = VK_TRUE; f.depthClamp = have.depthClamp; f.samplerAnisotropy = have.samplerAnisotropy; f.occlusionQueryPrecise = have.occlusionQueryPrecise; f.fillModeNonSolid = have.fillModeNonSolid; f.depthBounds = have.depthBounds; f.sampleRateShading = have.sampleRateShading; f.logicOp = have.logicOp; f.wideLines = have.wideLines; f.largePoints = have.largePoints; f.vertexPipelineStoresAndAtomics = have.vertexPipelineStoresAndAtomics; f.depthBiasClamp = VK_FALSE; f.shaderInt64 = have.shaderInt64; f.shaderStorageImageExtendedFormats = have.shaderStorageImageExtendedFormats; // Killzone 3's MLAA on the GPU works out the SPU's float steps in 64-bit integers (post_kz3.cpp)
    std::vector<VkExtensionProperties> ep; vkEnumerateDeviceExtensionProperties(vk.phys, nullptr, &n, nullptr); ep.resize(n); vkEnumerateDeviceExtensionProperties(vk.phys, nullptr, &n, ep.data());
    auto has = [&](const char* s) { for (auto& e : ep) if (!strcmp(e.extensionName, s)) return true; return false; }; ext.clear(); if (o.window) ext.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME); const bool metadata = colour_spaces && has(VK_EXT_HDR_METADATA_EXTENSION_NAME); if (metadata) ext.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME); hdr_listed = lists_hdr(); 
#ifdef _WIN32
    if (o.window && caps2 && has(VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME)) { ext.push_back(VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME); exclusive_ok = true; }
#endif
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT ed{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT }; VkPhysicalDeviceFeatures2 f2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 }; const char* no = getenv("KZ_NO_EDS");
#ifndef _WIN32
    const bool clocks = has(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME); if (clocks) ext.push_back(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
#endif
    if (has(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME) && !(no && *no == '1')) { f2.pNext = &ed; vkGetPhysicalDeviceFeatures2(vk.phys, &f2); vk.eds = ed.extendedDynamicState; } if (vk.eds) ext.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);
    VkPhysicalDeviceConditionalRenderingFeaturesEXT cr{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT }; const char* nc = getenv("KZ_NO_CONDITIONAL");
    if (has(VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME) && !(nc && *nc == '1')) { f2.pNext = &cr; vkGetPhysicalDeviceFeatures2(vk.phys, &f2); vk.conditional = cr.conditionalRendering; cr.inheritedConditionalRendering = VK_FALSE; cr.pNext = nullptr; } if (vk.conditional) ext.push_back(VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT gl{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT }; const char* nh = getenv("KZ_HALVES"); // KZ_HALVES=0: without
    if (vk.eds && has(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME) && has(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) && !(nh && *nh == '0')) {
        f2.pNext = &gl; vkGetPhysicalDeviceFeatures2(vk.phys, &f2); VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT lp{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT }; VkPhysicalDeviceProperties2 p2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 }; p2.pNext = &lp; vkGetPhysicalDeviceProperties2(vk.phys, &p2);
        vk.halves = gl.graphicsPipelineLibrary && lp.graphicsPipelineLibraryFastLinking; } if (vk.halves) { ext.push_back(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME); ext.push_back(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME); }
    VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(vk.phys, VK_FORMAT_D24_UNORM_S8_UINT, &fp); const char* d32 = getenv("KZ_D32"); bool d24 = fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT && fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT && !(d32 && *d32 == '1'); vk.depth24 = d24 ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;

    { const char* e = getenv("KZ_DEPTH_WAIT"); const char* const names[] = { VK_KHR_LOAD_STORE_OP_NONE_EXTENSION_NAME, VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME }; if (!(e && *e != '1')) for (const char* x : names) if (has(x) && !vk.store_none) { ext.push_back(x); vk.store_none = true; } } // KZ_DEPTH_WAIT=2: only the barrier (image_use)
    float prio = 1; VkDeviceQueueCreateInfo qi{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO }; qi.queueFamilyIndex = vk.family; qi.queueCount = 1; qi.pQueuePriorities = &prio;
    // Mesa on AMD (a Steam Deck) cuts packHalf2x16 off where the RSX rounds to the nearest, every step a little too dark; its conversion to a real 16-bit number rounds as it should, so its shaders use that (as in K2XPC)
    VkPhysicalDeviceShaderFloat16Int8Features f16{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES }; if (vk.props.apiVersion >= VK_API_VERSION_1_2) {
        VkPhysicalDeviceDriverProperties by{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES }; VkPhysicalDeviceProperties2 q{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 }; q.pNext = &by; vkGetPhysicalDeviceProperties2(vk.phys, &q);
        if (const char* e = getenv("KZ_REAL_HALF"); by.driverID == VK_DRIVER_ID_MESA_RADV && !(e && *e == '0')) { VkPhysicalDeviceFeatures2 has2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 }; has2.pNext = &f16; vkGetPhysicalDeviceFeatures2(vk.phys, &has2); vk.real_half = f16.shaderFloat16; f16.shaderInt8 = VK_FALSE; f16.pNext = nullptr; }
        VkPhysicalDeviceFloatControlsProperties fc{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES }; q.pNext = &fc; if (by.driverID == VK_DRIVER_ID_MESA_RADV && has(VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME)) vkGetPhysicalDeviceProperties2(vk.phys, &q);
        const char* e = getenv("KZ_POST_NATIVE"); vk.cuts = fc.shaderRoundingModeRTZFloat32 && fc.shaderDenormFlushToZeroFloat32 && !(e && *e == '0'); if (vk.cuts) ext.push_back(VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME); // the post effects count with the card's own floats; only where every result was compared (docs/POST_KZ3.md)
        vk.depth_direct = by.driverID == VK_DRIVER_ID_MESA_RADV; } // its 32-bit depth is read where it is, rounded to 24 bits by the program; AMD's own driver keeps the copies (depth_test.cpp)
    vk.depth_direct |= d24; if (const char* e = getenv("KZ_DEPTH_DIRECT")) vk.depth_direct = *e != '0';
    if(k3vr::enabled && !k3vr::extensions(ext,1)) k3vr::enabled=false;
    VkDeviceCreateInfo di{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO }; di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi; di.enabledExtensionCount = (u32)ext.size(); di.ppEnabledExtensionNames = ext.data(); di.pEnabledFeatures = &f; void* chain = nullptr; if (vk.real_half) chain = &f16; if (vk.eds) { ed.pNext = chain; chain = &ed; } if (vk.conditional) { cr.pNext = chain; chain = &cr; } if (vk.halves) { gl.pNext = chain; chain = &gl; } di.pNext = chain;
    if (VkPhysicalDeviceTimelineSemaphoreFeatures tl{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, (void*)di.pNext, VK_TRUE }; k3vr::timeline || getenv("KZ_GPU_WAITS")) { di.pNext = &tl; VKC(vkCreateDevice(vk.phys, &di, nullptr, &vk.dev)); } else VKC(vkCreateDevice(vk.phys, &di, nullptr, &vk.dev)); vkGetDeviceQueue(vk.dev, vk.family, 0, &vk.queue); if (metadata) hdr_metadata = (PFN_vkSetHdrMetadataEXT)vkGetDeviceProcAddr(vk.dev, "vkSetHdrMetadataEXT");
#ifndef _WIN32
    if (clocks) calibrate = (PFN_vkGetCalibratedTimestampsEXT)vkGetDeviceProcAddr(vk.dev, "vkGetCalibratedTimestampsEXT");
#endif
    if (exclusive_ok) surface_caps2 = (PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR)vkGetInstanceProcAddr(vk.inst, "vkGetPhysicalDeviceSurfaceCapabilities2KHR");
    if (vk.conditional) { vk.BeginConditional = (PFN_vkCmdBeginConditionalRenderingEXT)vkGetDeviceProcAddr(vk.dev, "vkCmdBeginConditionalRenderingEXT"); vk.EndConditional = (PFN_vkCmdEndConditionalRenderingEXT)vkGetDeviceProcAddr(vk.dev, "vkCmdEndConditionalRenderingEXT"); }
#define FN(x) vk.x = (PFN_vkCmd##x##EXT)vkGetDeviceProcAddr(vk.dev, "vkCmd" #x "EXT")
    if (vk.eds) { FN(SetCullMode); FN(SetFrontFace); FN(SetPrimitiveTopology); FN(SetDepthTestEnable); FN(SetDepthWriteEnable); FN(SetDepthCompareOp); FN(SetDepthBoundsTestEnable); FN(SetStencilTestEnable); FN(SetStencilOp); }
#undef FN
    // The number is packed in the maker's own way; the driver's text, where there is one, says what its installer calls it ("26.1.1 (AMD proprietary)")
    char number[48]; const u32 dv = vk.props.driverVersion; if (vk.props.vendorID == 0x10DE) snprintf(number, sizeof number, "%u.%u", dv >> 22, dv >> 14 & 255); else snprintf(number, sizeof number, "%u.%u.%u", dv >> 22, dv >> 12 & 1023, dv & 4095);
    VkPhysicalDeviceDriverProperties dp2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES }; if (vk.props.apiVersion >= VK_API_VERSION_1_2) { VkPhysicalDeviceProperties2 p2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 }; p2.pNext = &dp2; vkGetPhysicalDeviceProperties2(vk.phys, &p2); }
    vk.maker_driver = dp2.driverID == VK_DRIVER_ID_AMD_PROPRIETARY;
    kz_log("vulkan: %s, driver %s%s%s%s, API %u.%u, %s%s%s, %s", vk.props.deviceName, number, *dp2.driverInfo ? " (" : "", dp2.driverInfo, *dp2.driverInfo ? ")" : "", VK_API_VERSION_MAJOR(vk.props.apiVersion), VK_API_VERSION_MINOR(vk.props.apiVersion), vk.eds ? "dynamic state" : "no dynamic state", vk.conditional ? ", conditional rendering" : "", vk.halves ? ", pipelines from halves" : "", d24 ? "D24S8" : "D32S8");

    for (auto& b : batches) {
        VkCommandPoolCreateInfo pi{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO }; pi.queueFamilyIndex = vk.family; pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT; VKC(vkCreateCommandPool(vk.dev, &pi, nullptr, &b.pool));
        VkCommandBuffer cb[2]; VkCommandBufferAllocateInfo ci{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO }; ci.commandPool = b.pool; ci.commandBufferCount = 2; VKC(vkAllocateCommandBuffers(vk.dev, &ci, cb)); b.pre_cb = cb[0]; b.cb = cb[1];
        VkFenceCreateInfo fi{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; VKC(vkCreateFence(vk.dev, &fi, nullptr, &b.fence)); VkQueryPoolCreateInfo qp{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO }; qp.queryType = VK_QUERY_TYPE_OCCLUSION; qp.queryCount = QUERIES_PER_BATCH; VKC(vkCreateQueryPool(vk.dev, &qp, nullptr, &b.queries)); { VkQueryPoolCreateInfo tq{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO }; tq.queryType = VK_QUERY_TYPE_TIMESTAMP; tq.queryCount = marks_on ? MARKS : 2; VKC(vkCreateQueryPool(vk.dev, &tq, nullptr, &b.times)); }
    }
    VkSemaphoreCreateInfo si{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO }; for (auto& s : sem_acquire) VKC(vkCreateSemaphore(vk.dev, &si, nullptr, &s));
    { const char* e = getenv("KZ_ACQUIRE_BY"); by_semaphore = e ? *e == 's' : vk.props.vendorID == 0x8086; if (by_semaphore) kz_log("display: the GPU waits for the display's images (semaphores)"); }
    vmem_ring_base = MIRROR_SIZE; constexpr VkBufferUsageFlags RU = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VU = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    static const char* direct = getenv("KZ_DIRECT"); if (direct_memory(5ull << 30) && !(direct && *direct == '1')) ring = buffer_direct(RING_SIZE + UBO_SLACK, RU); const bool constants_there = ring.b != VK_NULL_HANDLE; if (!ring.b) ring = buffer_create(RING_SIZE + UBO_SLACK, RU, true);
    if (direct_memory(2ull << 30)) vmem = buffer_direct(MIRROR_SIZE + VRING_SIZE, VU); vring_there = vmem.b != VK_NULL_HANDLE; if (!vring_there) { vstage = buffer_create(VRING_SIZE, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true); vmem = buffer_create(MIRROR_SIZE + VRING_SIZE, VU, false); }
    kz_log("gpu: vertices %s, constants and indices %s", vring_there ? "written into the card's memory" : "copied to the card for each batch", constants_there ? "in the card's memory" : "in the computer's");

    auto layout = [](std::vector<VkDescriptorSetLayoutBinding> b) { VkDescriptorSetLayoutCreateInfo ci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO }; ci.bindingCount = (u32)b.size(); ci.pBindings = b.data(); VkDescriptorSetLayout l; VKC(vkCreateDescriptorSetLayout(vk.dev, &ci, nullptr, &l)); return l; };
    set_state = layout({ { B_VERTEX, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT }, { B_VS, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT }, { B_FS, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT } });
    std::vector<VkDescriptorSetLayoutBinding> t; for (u32 i = 0; i < 16; i++) t.push_back({ i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT }); set_tex = layout(t);
    set_capture = layout({ { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT } });
    VkDescriptorSetLayout sl[] = { set_state, set_tex, set_capture }; VkPushConstantRange pc{ VK_SHADER_STAGE_FRAGMENT_BIT, 0, 64 }; VkPipelineLayoutCreateInfo pl{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO }; pl.setLayoutCount = 3; pl.pSetLayouts = sl; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &pc; VKC(vkCreatePipelineLayout(vk.dev, &pl, nullptr, &pipe_layout));
    VkDescriptorPoolSize ps[] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 }, { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2 } }; VkDescriptorPoolCreateInfo dp{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO }; dp.maxSets = 1; dp.poolSizeCount = 2; dp.pPoolSizes = ps; VkDescriptorPool pool; VKC(vkCreateDescriptorPool(vk.dev, &dp, nullptr, &pool));
    VkDescriptorSetAllocateInfo da{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO }; da.descriptorPool = pool; da.descriptorSetCount = 1; da.pSetLayouts = &set_state; VKC(vkAllocateDescriptorSets(vk.dev, &da, &state_set));
    VkDescriptorBufferInfo bi[3] = { { vmem.b, 0, MIRROR_SIZE + VRING_SIZE }, { ring.b, 0, 16384 }, { ring.b, 0, 16384 } }; VkWriteDescriptorSet w[3]; for (u32 i = 0; i < 3; i++) { w[i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }; w[i].dstSet = state_set; w[i].dstBinding = i; w[i].descriptorCount = 1; w[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; w[i].pBufferInfo = &bi[i]; } vkUpdateDescriptorSets(vk.dev, 3, w, 0, nullptr);
    if(k3vr::enabled && !k3vr::start(queue_lock)) kz_log("K3VR: session unavailable, desktop only");
    quit = false; recorder = std::thread(recorder_main); batch_open();
}
void vk_shutdown() {
    batch_wait(cur->id); { std::lock_guard g(work_mutex); quit = true; } work_cv.notify_all(); recorder.join();
    k3vr::stop();
    if (shower.joinable()) { bool idle; { std::unique_lock g(show_lock); fetch = rebuild = false; show_quit = true; show_cv.notify_all(); idle = show_cv.wait_for(g, std::chrono::seconds(3), [] { return shower_gone; }); }
        if (!idle) { kz_log("display: the driver has not come back; the game ends without waiting for it"); shower.detach(); return; } shower.join(); } vkDeviceWaitIdle(vk.dev);
}
}
void display_mode_changed() { rsx::display_mode_post(); } void picture_shape_changed() { rsx::picture_shape_post(); }

// The card the game runs on, once vk_init has chosen it: is it built into the processor, so that both live on the same few watts?
bool gpu_shares_power() { static const char* e = getenv("KZ_INTEGRATED"); return e ? *e == '1' : rsx::vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU; }
// Before the settings are read, long before vk_init: will the game run on graphics built into the processor? The same choice as there (a card of its own goes first), with an
// instance of its own that is gone again afterwards. KZ_INTEGRATED=1 or 0: tests.
bool gpu_integrated() {
    if (const char* e = getenv("KZ_INTEGRATED")) return *e == '1';
    VkApplicationInfo ai{ VK_STRUCTURE_TYPE_APPLICATION_INFO }; ai.apiVersion = VK_API_VERSION_1_1; VkInstanceCreateInfo ii{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO }; ii.pApplicationInfo = &ai;
    VkInstance inst; if (vkCreateInstance(&ii, nullptr, &inst) != VK_SUCCESS) return false; // vk_init says what is wrong
    uint32_t n = 0; vkEnumeratePhysicalDevices(inst, &n, nullptr); std::vector<VkPhysicalDevice> pd(n); vkEnumeratePhysicalDevices(inst, &n, pd.data()); pd.resize(n); bool own = false, built_in = false;
    for (auto p : pd) { VkPhysicalDeviceProperties q; vkGetPhysicalDeviceProperties(p, &q); if (q.apiVersion < VK_API_VERSION_1_1) continue; own |= q.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU; built_in |= q.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU; }
    vkDestroyInstance(inst, nullptr); return built_in && !own;
}
