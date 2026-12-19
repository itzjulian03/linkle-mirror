// bo_moves v1.1: Bo only side-steps and grabs, plus adjustable Bo size.
#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

#include "d/actor/d_a_npc_wrestler.h"
#include "d/d_com_inf_game.h"
#include "m_Do/m_Do_controller_pad.h"

#include <cstdint>

DEFINE_MOD();
IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);

DEFINE_HOOK(&daNpcWrestler_c::Execute, WrestlerExecute);
DEFINE_HOOK_SYMBOL("daNpcWrestler_c::sumouWait", bool(daNpcWrestler_c*, void*), WrestlerSumouWait);

namespace {

// ---- Settings (edit these, then rebuild) ----
constexpr bool MOVES_ENABLED = true;   // false = leave Bo's moves alone
constexpr int GRAB_PERCENT = 60;       // chance (0-100) that Bo grabs instead of side-stepping
constexpr float START_SCALE = 1.25f;   // Bo's size, 1.0 = normal
constexpr float SCALE_STEP = 0.05f;    // how much Y / Z change it per press

enum BoAction : int {
    BO_WALK = 1,  // side step
    BO_GRAB = 3,  // tackle / grab
};

uint32_t g_rng = 0x2468ACEu;
int g_choice = BO_GRAB;
bool g_waitThisFrame = false;
bool g_waitLastFrame = false;
float g_scale = START_SCALE;

uint32_t next_rand() {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

bool is_bo(daNpcWrestler_c* w) {
    return w != nullptr && w->getWrestlerType() == 0;  // type 0 = Bo, type 1 = Elder Goron
}

void pick_move() {
    g_choice = (static_cast<int>(next_rand() % 100) < GRAB_PERCENT) ? BO_GRAB : BO_WALK;
    mods::log::info("bo move = {}", g_choice);
}

void poll_size_buttons() {
    bool changed = false;
    if (mDoCPd_c::getTrigY(PAD_1)) {
        g_scale += SCALE_STEP;
        changed = true;
    }
    if (mDoCPd_c::getTrigZ(PAD_1)) {
        g_scale -= SCALE_STEP;
        changed = true;
    }
    if (g_scale < 0.5f) g_scale = 0.5f;
    if (g_scale > 3.0f) g_scale = 3.0f;
    if (changed) {
        mods::log::info("bo size percent = {}", static_cast<int>(g_scale * 100.0f + 0.5f));
    }
}

HookAction on_execute_pre(ModContext*, void* args, void*, void*) {
    auto* w = mods::arg<daNpcWrestler_c*>(args, 0);
    if (is_bo(w)) {
        g_waitLastFrame = g_waitThisFrame;
        g_waitThisFrame = false;
        poll_size_buttons();
    }
    return HOOK_CONTINUE;
}

// Applied after the game has run Bo's update, so nothing resets it before drawing.
void on_execute_post(ModContext*, void* args, void*, void*) {
    auto* w = mods::arg<daNpcWrestler_c*>(args, 0);
    if (is_bo(w)) {
        w->scale.x = g_scale;
        w->scale.y = g_scale;
        w->scale.z = g_scale;
    }
}

HookAction on_wait_pre(ModContext*, void* args, void*, void*) {
    auto* w = mods::arg<daNpcWrestler_c*>(args, 0);
    if (MOVES_ENABLED && is_bo(w)) {
        if (!g_waitLastFrame) {
            pick_move();
        }
        g_waitThisFrame = true;
        w->mWrestlerAction = g_choice;
    }
    return HOOK_CONTINUE;
}

void on_wait_post(ModContext*, void* args, void*, void*) {
    auto* w = mods::arg<daNpcWrestler_c*>(args, 0);
    if (MOVES_ENABLED && is_bo(w)) {
        w->mWrestlerAction = g_choice;
    }
}

}  // namespace

extern "C" {

MOD_EXPORT ModResult mod_initialize(ModError* error) {
    if (mods::hook::add_pre<WrestlerExecute>(on_execute_pre) != MOD_OK ||
        mods::hook::add_post<WrestlerExecute>(on_execute_post) != MOD_OK)
    {
        return mods::set_error(error, MOD_ERROR, "failed to hook daNpcWrestler_c::Execute");
    }
    if (mods::hook::add_pre<WrestlerSumouWait>(on_wait_pre) != MOD_OK ||
        mods::hook::add_post<WrestlerSumouWait>(on_wait_post) != MOD_OK)
    {
        return mods::set_error(error, MOD_ERROR,
            "failed to hook daNpcWrestler_c::sumouWait (symbol missing or inlined)");
    }
    mods::log::info("bo_moves v1.1 loaded");
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) { return MOD_OK; }

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    mods::log::info("bo_moves unloaded");
    return MOD_OK;
}
}
