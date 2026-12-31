// ASPECT RATIO: pictures wider or taller than 16:9 (docs/PC_SETTINGS.md). As in K2XPC the engine always draws a picture of 1280x720 and the renderer makes it as wide and as high as the player wants.
#include "hle.h"
#include "k3vr.h"
#include "port_settings.h"
#include "services.h"
#include <cmath>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#define HOOK(a) PPU_FUNC(orig_##a); PPU_FUNC(sub_##a); PPU_FUNC(sub_##a)
static float ldf(u32 a) { const u32 v = ld32(g_mem + a); float f; memcpy(&f, &v, 4); return f; }
static void stf(u32 a, float f) { u32 v; memcpy(&v, &f, 4); st32(g_mem + a, v); }
static bool logs() { static const bool b = getenv("KZ_ASPECT_LOG") != nullptr; return b; }
static std::string trace(PPUContext& ctx) { std::string s; char t[16]; snprintf(t, 16, "%X", (u32)ctx.lr); s = t; u32 sp = (u32)ctx.r[1]; for (int i = 0; i < 6 && sp; i++) { sp = ld32(g_mem + sp + 4); if (!sp || sp & 3 || !guest_mapped(sp)) break; snprintf(t, 16, " %X", ld32(g_mem + sp + 20)); s += t; } return s; }
static void once(const std::string& what) { static std::mutex m; static std::set<std::string> told; std::lock_guard g(m); if (told.size() < 400 && told.insert(what).second) kz_log("shape: %s", what.c_str()); }
// sub_00805EC8 says what shape the picture has. The camera (sub_00397C38) asks twice: first to make the angle from top to bottom of the one from side to side, by dividing by the shape, then to keep the
// shape itself. The view of the weapon and the arms (sub_00811240, called twice by sub_00812310) only wants the first; its shape it takes from the player's view. So a wide picture goes on dividing by
// 16:9, which leaves top to bottom as it is and shows more at the sides, and a picture taller than 16:9 divides by its own shape: more above and below. At 16:9 nothing is changed.
static constexpr float NORMAL = 16 / 9.f; static bool normal(float s) { return std::fabs(s - NORMAL) < .001f; }
HOOK(00805EC8) {
    const u32 lr = (u32)ctx.lr; orig_00805EC8(ctx, base); const float s = picture_shape();
    if (!normal(s) && !(s > NORMAL && (lr == 0x397CB0 || lr == 0x8129EC || lr == 0x812BDC))) ctx.f[1].d = (float)ctx.f[1].d * s / NORMAL; // a part of the engine's own answer: two players' halves have another shape than the whole
    if (logs()) once("asked by " + trace(ctx) + ", said " + std::to_string(ctx.f[1].d));
}
// How far away scenery changes to a simpler version, or ends: the camera's scale (+178, made by sub_00806398), by which distances are multiplied before they are compared. It is the camera's angle from
// top to bottom against that of a normal picture, for which it divides by the shape. A wide picture keeps its angle (above), so the scale came out larger by as much as the picture is wider: at 32:9 low
// walls and stairs went at half the distance. In a taller picture both angles grow.
// LEVEL OF DETAIL makes the same scale larger or smaller, but only where a view of the scene is made of the camera (812D68, which puts it at the view's +7F0; what the lights draw into their shadow maps
// goes by it too). The two others who ask (4E37D8, 4E3B30) tell the level's streaming where the cameras are; they keep the console's number.
// LEVEL OF DETAIL. A view has two numbers: +7F0 times the distance chooses the model, and an object is no longer drawn when that passes its last distance times +7F4. Below 100 % both grow, so that models
// get coarser but nothing goes away (with +7F0 alone, walls that give cover vanished); above 100 % only +7F0 shrinks, so that objects are also seen from farther
HOOK(00812D68) { const u32 view = (u32)ctx.r[7]; orig_00812D68(ctx, base); if (const int percent = lod_percent(); percent < 100) stf32(base + view + 2036, ldf32(base + view + 2036) * (100.f / percent)); }
HOOK(00805EE8) { const u32 lr = (u32)ctx.lr; orig_00805EE8(ctx, base); const float s = picture_shape(); if (s > NORMAL && !normal(s)) ctx.f[1].d = (float)ctx.f[1].d * NORMAL / s; if (lr == 0x812FE4) if (const int percent = lod_percent(); percent != 100) ctx.f[1].d = (float)ctx.f[1].d * (100.f / percent); if (logs()) once("detail scale " + std::to_string(ctx.f[1].d) + " for " + trace(ctx)); }
HOOK(00037A44) {
    if (logs()) { const u32 f = (u32)ctx.r[4]; char t[200]; const float w = ldf(f + 16) - ldf(f + 12), h = ldf(f + 20) - ldf(f + 24); snprintf(t, 200, ": type %X, near %.3g far %.4g, l r t b %.3f %.3f %.3f %.3f, shape %.3f", ld32(g_mem + f), ldf(f + 4), ldf(f + 8), ldf(f + 12), ldf(f + 16), ldf(f + 20), ldf(f + 24), h ? w / h : 0); 
        static std::mutex m; static std::set<u64> seen; std::lock_guard g(m); if (seen.insert((u64)(u32)ctx.lr << 32 | (u32)(int)((h ? w / h : 0) * 100)).second && seen.size() < 200) kz_log("view: from %s%s", trace(ctx).c_str(), t); }
    orig_00037A44(ctx, base);
}
// What the HUD pins to a place in the world (the marks of objectives, comrades and rockets) and the spread of the crosshair it works out with the player's view, and puts them on its page of 1280x720.
// That page is 16:9 in the middle of the picture (flat_draw in gpu/state.cpp), so the HUD needs a view of that shape: the same without what a wide or tall picture shows more of. All of it asks
// sub_0080BD78 for the player's frustum {type, +4 near, far, left, right, top, bottom, ..} and makes its view of that; nothing else asks it.
HOOK(0080BD78) { // (player, where to) -> 1: there is one
    const u32 f = (u32)ctx.r[4]; orig_0080BD78(ctx, base); const float shape = picture_shape(); if (!(u32)ctx.r[3] || normal(shape)) return;
    const float part = shape > NORMAL ? NORMAL / shape : shape / NORMAL; for (u32 at : { shape > NORMAL ? 12u : 20u, shape > NORMAL ? 16u : 24u }) stf(f + at, ldf(f + at) * part);
}
// The native stereo pass first builds a center frustum, then two view
// frusta. Only the transient world camera is changed. The first-person
// weapon keeps the game's reduced depth and HUD convergence is unchanged.
static void stereoCamera(u32 caller, u32 desc) {
    if (caller != 0x8124CC && caller != 0x810F5C) return;
    struct Pair {
        float center[3], right[3], spacing, nearPlane;
        int remaining;
    };
    static thread_local Pair pair{};
    if (caller == 0x8124CC) {
        pair.remaining = 0;
        const float mm = k3vr::eyeSpacingMM();
        if (mm == 0 || !stereo_layout()) return;
        pair.spacing = mm;
        pair.nearPlane = ldf(desc + 4);
        for (int k = 0; k < 3; ++k) {
            pair.center[k] = ldf(desc + 28 + 4*k);
            pair.right[k] = ldf(desc + 40 + 4*k);
        }
        pair.remaining = 2;
        return;
    }
    if (!pair.remaining) return;
    --pair.remaining;
    float offset = 0, length = 0, error = 0, delta[3];
    for (int k = 0; k < 3; ++k) {
        const float r = pair.right[k];
        delta[k] = ldf(desc + 28 + 4*k) - pair.center[k];
        offset += delta[k]*r;
        length += r*r;
        error += std::fabs(r - ldf(desc + 40 + 4*k));
    }
    float lateral = 0;
    for (int k = 0; k < 3; ++k)
        lateral += std::fabs(delta[k] - offset*pair.right[k]);
    // Guard the call site, basis and actual eye translation. Leave unusual
    // cameras (including zero separation) untouched.
    if (!(std::fabs(length-1) < .002f && error < .002f && lateral < .002f &&
          std::fabs(offset) > .001f && std::fabs(offset) < .15f &&
          pair.nearPlane == ldf(desc + 4))) {
        if (getenv("KZ_VR_TRACE")) {
            static thread_local int miss = 0;
            if (miss++ < 4) kz_log("K3VR: IPD skipped offset=%.6f basis=%.4f diff=%.4f lateral=%.5f near=%.4f/%.4f",
                  offset, length, error, lateral, pair.nearPlane, ldf(desc+4));
        }
        return;
    }
    const float half = std::copysign(pair.spacing * .0005f, offset);
    for (int k = 0; k < 3; ++k)
        stf(desc + 28 + 4*k, pair.center[k] + half*pair.right[k]);
    static thread_local unsigned count = 0;
    if (count++ < 2 || (count % 240 < 2 && getenv("KZ_VR_TRACE"))) {
        float actual = 0;
        for (int k = 0; k < 3; ++k)
            actual += (ldf(desc+28+4*k) - pair.center[k])*pair.right[k];
        kz_log("K3VR: world eye offset %.3f -> %.3f mm (IPD %.2f mm)", offset*1000, actual*1000, pair.spacing);
    }
}
HOOK(00329F88) {
    stereoCamera((u32)ctx.lr, (u32)ctx.r[4]);
    if (logs()) { const u32 f = (u32)ctx.r[4]; const float h = ldf(f + 20) - ldf(f + 24); char t[120]; snprintf(t, 120, "matrices for %X: type %X, shape %.3f", (u32)ctx.lr, ld32(g_mem + f), h ? (ldf(f + 16) - ldf(f + 12)) / h : 0); once(t); }
    orig_00329F88(ctx, base);
}
