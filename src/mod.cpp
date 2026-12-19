// linkle_mirror: mirror Linkle's model left-to-right for the whole sumo part.
// The world, camera and Bo stay normal. Only her model is flipped.
//
// How it works:
//   * "Sumo part" = a daNpcWrestler_c (Bo or the Elder Goron) is executing. Same trick as the
//     bo_sumo mod's in_bo_match(): the wrestler's Execute stamps a frame counter, and "recent" means
//     we are in the sumo scene. No sumo action IDs are used.
//   * While that is true, her J3D model's base scale X is forced negative around her execute (so her
//     skeleton, and anything attached to it, is computed mirrored) and around her draw.
//   * A negative scale flips triangle winding, so around her draw we also swap front/back culling on
//     her materials and restore it afterward.
//
// UNVERIFIED NAMES (the compiler will tell us): daAlink_c::execute, daAlink_c::draw,
// daAlink_c::mpLinkModel, and the J3D getters used below.

#include "mods/service.hpp"
#include "mods/svc/config.h"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

#include "d/actor/d_a_alink.h"
#include "d/actor/d_a_npc_wrestler.h"
#include "d/d_com_inf_game.h"

#include <cmath>
#include <cstdint>
#include <vector>

DEFINE_MOD();
IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);
IMPORT_SERVICE(ConfigService, svc_config);

DEFINE_HOOK(&daNpcWrestler_c::Execute, WrestlerExecute);
DEFINE_HOOK(&daAlink_c::execute, LinkExecute);
DEFINE_HOOK(&daAlink_c::draw, LinkDraw);

namespace {

ConfigVarHandle g_varMirror = 0;  // true = mirror Linkle during the sumo part
ConfigVarHandle g_varCull = 0;    // true = swap culling while drawing her (turn off to test)

bool g_mirror = true;
bool g_swapCull = true;

uint32_t g_frame = 0;
uint32_t g_lastWrestlerTick = 0xFFFFFF00u;

// Original cull mode of every material on her model, so we restore exactly what the game had.
std::vector<uint8_t> g_savedCull;
bool g_cullSwapped = false;

bool in_sumo() {
    return static_cast<uint32_t>(g_frame - g_lastWrestlerTick) <= 3;
}

bool should_mirror() {
    return g_mirror && in_sumo();
}

void refresh_config() {
    bool b = false;
    if (svc_config->get_bool(mod_ctx, g_varMirror, &b) == MOD_OK) {
        g_mirror = b;
    }
    if (svc_config->get_bool(mod_ctx, g_varCull, &b) == MOD_OK) {
        g_swapCull = b;
    }
}

// Force the sign of the model's base scale X. Idempotent: calling it twice is harmless.
void set_mirrored(daAlink_c* link, bool mirrored) {
    J3DModel* m = link->mpLinkModel;
    if (m == nullptr) {
        return;
    }
    Vec* s = m->getBaseScale();
    const float mag = std::fabs(s->x);
    s->x = mirrored ? -mag : mag;
}

// GX cull modes: 0 = none, 1 = front, 2 = back. Swap front and back, leave none alone.
uint8_t swap_cull(uint8_t c) {
    if (c == 1) {
        return 2;
    }
    if (c == 2) {
        return 1;
    }
    return c;
}

void cull_swap_on(daAlink_c* link) {
    J3DModel* m = link->mpLinkModel;
    if (m == nullptr || g_cullSwapped) {
        return;
    }
    J3DModelData* d = m->getModelData();
    const u16 n = d->getMaterialNum();
    g_savedCull.assign(n, 0);
    for (u16 i = 0; i < n; ++i) {
        J3DColorBlock* cb = d->getMaterialNodePointer(i)->getColorBlock();
        g_savedCull[i] = cb->getCullMode();
        cb->setCullMode(swap_cull(g_savedCull[i]));
    }
    g_cullSwapped = true;
}

void cull_swap_off(daAlink_c* link) {
    J3DModel* m = link->mpLinkModel;
    if (m == nullptr || !g_cullSwapped) {
        return;
    }
    J3DModelData* d = m->getModelData();
    const u16 n = d->getMaterialNum();
    for (u16 i = 0; i < n && i < g_savedCull.size(); ++i) {
        d->getMaterialNodePointer(i)->getColorBlock()->setCullMode(g_savedCull[i]);
    }
    g_cullSwapped = false;
}

// ---------------------------------------------------------------------------------------------

HookAction on_wrestler_execute_pre(ModContext*, void*, void*, void*) {
    g_lastWrestlerTick = g_frame;
    return HOOK_CONTINUE;
}

// Flip before her execute so the skeleton (and Bo's hands, which attach to it) is computed mirrored.
HookAction on_link_execute_pre(ModContext*, void* args, void*, void*) {
    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (should_mirror()) {
        set_mirrored(link, true);
    }
    return HOOK_CONTINUE;
}

// Leave mirrored through the draw. If the mod is switched off or sumo ends, put her back.
void on_link_execute_post(ModContext*, void* args, void*, void*) {
    auto* link = mods::arg<daAlink_c*>(args, 0);
    set_mirrored(link, should_mirror());
}

HookAction on_link_draw_pre(ModContext*, void* args, void*, void*) {
    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (should_mirror()) {
        set_mirrored(link, true);
        if (g_swapCull) {
            cull_swap_on(link);
        }
    }
    return HOOK_CONTINUE;
}

void on_link_draw_post(ModContext*, void* args, void*, void*) {
    auto* link = mods::arg<daAlink_c*>(args, 0);
    cull_swap_off(link);
}

ModResult register_bool(const char* name, bool def, ConfigVarHandle* out) {
    ConfigVarDesc d = CONFIG_VAR_DESC_INIT;
    d.name = name;
    d.type = CONFIG_VAR_BOOL;
    d.default_bool = def;
    return svc_config->register_var(mod_ctx, &d, out);
}

}  // namespace

extern "C" {

MOD_EXPORT ModResult mod_initialize(ModError* error) {
    if (register_bool("mirror", true, &g_varMirror) != MOD_OK ||
        register_bool("swap_cull", true, &g_varCull) != MOD_OK)
    {
        return mods::set_error(error, MOD_ERROR, "failed to register config vars");
    }
    refresh_config();

    if (mods::hook::add_pre<WrestlerExecute>(on_wrestler_execute_pre) != MOD_OK) {
        return mods::set_error(error, MOD_ERROR, "failed to hook daNpcWrestler_c::Execute");
    }
    if (mods::hook::add_pre<LinkExecute>(on_link_execute_pre) != MOD_OK ||
        mods::hook::add_post<LinkExecute>(on_link_execute_post) != MOD_OK)
    {
        return mods::set_error(error, MOD_ERROR, "failed to hook daAlink_c::execute");
    }
    if (mods::hook::add_pre<LinkDraw>(on_link_draw_pre) != MOD_OK ||
        mods::hook::add_post<LinkDraw>(on_link_draw_post) != MOD_OK)
    {
        return mods::set_error(error, MOD_ERROR, "failed to hook daAlink_c::draw");
    }

    mods::log::info("linkle_mirror initialized");
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    ++g_frame;
    refresh_config();
    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    mods::log::info("linkle_mirror unloaded");
    return MOD_OK;
}
}
