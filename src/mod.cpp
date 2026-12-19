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
// NEW in this version:
//   * Ear fix: every material named "al_ear*" (bls.bmd > al_ear_m) gets its own culling, found by name.
//     Config: ear_mode (0 = culling off, 1 = swap, 2 = leave as is).
//   * Hands: set cull_mask to 9 (body + hands) first. If still see-through, press D-pad Up (culling
//     OFF on the masked parts). Axis settings (hand_axis) still work as before.
//   * Alignment: align_x / align_y / align_z shift HER during her execute, in her own frame, in
//     tenths of a game unit (50 = 5.0 units). x = her right, y = up, z = her forward. Flip the sign
//     if she moves the wrong way.
//
// UNVERIFIED NAMES (the compiler will tell us): daAlink_c::execute, daAlink_c::draw,
// daAlink_c::mpLinkModel, link->current.pos, link->shape_angle.y, mDoCPd_c::getHoldLeft/Right and the
// J3D getters used below.

#include "mods/service.hpp"
#include "mods/svc/config.h"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

#include "d/actor/d_a_alink.h"
#include "d/actor/d_a_npc_wrestler.h"
#include "d/d_com_inf_game.h"
#include "m_Do/m_Do_controller_pad.h"

#include <cmath>
#include <cstring>
#include <string>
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

ConfigVarHandle g_varFaceAxis = 0;  // axis (0=X 1=Y 2=Z, 3=none) flipped on face + hat
ConfigVarHandle g_varHandAxis = 0;  // same, for the hands model
ConfigVarHandle g_varBootAxis = 0;  // same, for the boots
ConfigVarHandle g_varMask = 0;    // which of her models get the cull swap (bit mask, see collect_models)

ConfigVarHandle g_varEarMode = 0;  // ear (material "al_ear*"): 0 = culling off, 1 = swap, 2 = leave as is
ConfigVarHandle g_varAlignX = 0;   // tenths of a unit, her right
ConfigVarHandle g_varAlignY = 0;   // tenths of a unit, up
ConfigVarHandle g_varAlignZ = 0;   // tenths of a unit, her forward
ConfigVarHandle g_varCullNone = 0; // true = culling OFF on the cull_mask parts (same as D-pad Up)

bool g_mirror = true;
bool g_swapCull = true;
int64_t g_faceAxis = 2;
int64_t g_handAxis = 2;
int64_t g_bootAxis = 0;
int64_t g_cullMask = 9;   // body only; the other parts are mirrored by scale instead (see set_mirrored)
int64_t g_earMode = 0;
int64_t g_alignX = 30;
int64_t g_alignY = 0;
int64_t g_alignZ = 0;
int64_t g_padXor = 0;     // live toggles from the D-pad: Down flips the face bit
bool g_prevUp = false;
bool g_prevDown = false;
bool g_cullNoneCfg = false;
bool g_cullNone = false;   // D-pad Up: false = swap front/back culling, true = turn culling OFF (double-sided)
bool g_swappedNone = false;
daAlink_c* g_lastLink = nullptr;     // last Link we touched, so mod_shutdown can undo our changes
uint32_t g_lastLinkFrame = 0xFFFFFF00u;

bool cull_none_eff() {
    return g_cullNone != g_cullNoneCfg;
}

int64_t effective_mask() {
    return g_cullMask ^ g_padXor;
}

uint32_t g_frame = 0;
uint32_t g_lastWrestlerTick = 0xFFFFFF00u;

// Original cull mode of every material on her model, so we restore exactly what the game had.
constexpr int MAX_MODELS = 8;
std::vector<uint8_t> g_savedCull[MAX_MODELS];
bool g_cullSwapped = false;

// Her visible body is several separate J3D models. Fixed slots, so the mask bit for each is stable:
//   1 = body, 2 = face, 4 = hat, 8 = hands, 16 = left boot, 32 = right boot
// Slots whose bit is off (or whose model doesn't exist right now) are nullptr.
void collect_models(daAlink_c* link, int64_t mask, J3DModel** out) {
    J3DModel* all[MAX_MODELS] = {
        link->mpLinkModel,        link->mpLinkFaceModel,    link->mpLinkHatModel,
        link->mpLinkHandModel,    link->mpLinkBootModels[0], link->mpLinkBootModels[1],
        nullptr,                  nullptr,
    };
    for (int k = 0; k < MAX_MODELS; ++k) {
        out[k] = ((mask >> k) & 1) ? all[k] : nullptr;
    }
}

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
    if (svc_config->get_bool(mod_ctx, g_varCullNone, &b) == MOD_OK) {
        g_cullNoneCfg = b;
    }
    int64_t i = 0;
    if (svc_config->get_int(mod_ctx, g_varMask, &i) == MOD_OK) {
        g_cullMask = i;
    }
    if (svc_config->get_int(mod_ctx, g_varFaceAxis, &i) == MOD_OK) {
        g_faceAxis = i;
    }
    if (svc_config->get_int(mod_ctx, g_varHandAxis, &i) == MOD_OK) {
        g_handAxis = i;
    }
    if (svc_config->get_int(mod_ctx, g_varBootAxis, &i) == MOD_OK) {
        g_bootAxis = i;
    }
    if (svc_config->get_int(mod_ctx, g_varEarMode, &i) == MOD_OK) {
        g_earMode = i;
    }
    if (svc_config->get_int(mod_ctx, g_varAlignX, &i) == MOD_OK) {
        g_alignX = i;
    }
    if (svc_config->get_int(mod_ctx, g_varAlignY, &i) == MOD_OK) {
        g_alignY = i;
    }
    if (svc_config->get_int(mod_ctx, g_varAlignZ, &i) == MOD_OK) {
        g_alignZ = i;
    }
}

// Make every component of the base scale positive, then (when mirroring) negate one axis.
// axis: 0 = X, 1 = Y, 2 = Z, anything else = leave unflipped.
void flip_axis(J3DModel* m, bool mirrored, int64_t axis) {
    if (m == nullptr) {
        return;
    }
    Vec* s = m->getBaseScale();
    s->x = std::fabs(s->x);
    s->y = std::fabs(s->y);
    s->z = std::fabs(s->z);
    if (!mirrored) {
        return;
    }
    if (axis == 0) {
        s->x = -s->x;
    } else if (axis == 1) {
        s->y = -s->y;
    } else if (axis == 2) {
        s->z = -s->z;
    }
}

// Body is flipped on X (her left-right in model space). Her face/hat, hands and boots are separate
// models hung off her skeleton, so their own left-right axis can be different: each has a setting.
void set_mirrored(daAlink_c* link, bool mirrored) {
    flip_axis(link->mpLinkModel, mirrored, 0);
    flip_axis(link->mpLinkFaceModel, mirrored, g_faceAxis);
    flip_axis(link->mpLinkHatModel, mirrored, g_faceAxis);
    flip_axis(link->mpLinkHandModel, mirrored, g_handAxis);
    flip_axis(link->mpLinkBootModels[0], mirrored, g_bootAxis);
    flip_axis(link->mpLinkBootModels[1], mirrored, g_bootAxis);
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

int64_t g_swappedMask = 0;

void cull_swap_on(daAlink_c* link) {
    if (g_cullSwapped) {
        return;
    }
    g_swappedMask = effective_mask();
    g_swappedNone = cull_none_eff();
    J3DModel* models[MAX_MODELS];
    collect_models(link, g_swappedMask, models);
    for (int k = 0; k < MAX_MODELS; ++k) {
        g_savedCull[k].clear();
        if (models[k] == nullptr) {
            continue;
        }
        J3DModelData* d = models[k]->getModelData();
        const u16 n = d->getMaterialNum();
        g_savedCull[k].assign(n, 0);
        for (u16 i = 0; i < n; ++i) {
            J3DColorBlock* cb = d->getMaterialNodePointer(i)->getColorBlock();
            g_savedCull[k][i] = cb->getCullMode();
            cb->setCullMode(g_swappedNone ? 0 : swap_cull(g_savedCull[k][i]));
        }
    }
    g_cullSwapped = true;
}

void cull_swap_off(daAlink_c* link) {
    if (!g_cullSwapped) {
        return;
    }
    J3DModel* models[MAX_MODELS];
    collect_models(link, g_swappedMask, models);
    for (int k = 0; k < MAX_MODELS; ++k) {
        if (models[k] == nullptr) {
            continue;
        }
        J3DModelData* d = models[k]->getModelData();
        const u16 nowCount = d->getMaterialNum();
        for (u16 i = 0; i < g_savedCull[k].size() && i < nowCount; ++i) {
            d->getMaterialNodePointer(i)->getColorBlock()->setCullMode(g_savedCull[k][i]);
        }
    }
    g_cullSwapped = false;
}

// ---------------------------------------------------------------------------------------------
// Ear fix: find every material whose name contains "al_ear" (bls.bmd > al_ear_m) on any of her models
// and give it its own culling, after the normal swap. ear_mode: 0 = culling off, 1 = swap the
// current mode, 2 = leave as is.

struct EarEntry {
    J3DModel* m;
    u16 idx;
    uint8_t saved;
};
std::vector<EarEntry> g_ear;
bool g_earOn = false;
bool g_namesLogged = false;

void all_models(daAlink_c* link, J3DModel** out) {
    collect_models(link, 0x3F, out);
}

const char* mat_name(J3DModelData* d, u16 i) {
    JUTNameTab* t = d->getMaterialName();
    return t != nullptr ? t->getName(i) : nullptr;
}

// One-time list of every material name on each of her models, so the log shows where things are.
void log_names(daAlink_c* link) {
    if (g_namesLogged) {
        return;
    }
    g_namesLogged = true;
    J3DModel* models[MAX_MODELS];
    all_models(link, models);
    for (int k = 0; k < MAX_MODELS; ++k) {
        if (models[k] == nullptr) {
            continue;
        }
        J3DModelData* d = models[k]->getModelData();
        const u16 n = d->getMaterialNum();
        for (u16 i = 0; i < n; ++i) {
            const char* nm = mat_name(d, i);
            std::string line = "linkle_mirror: slot " + std::to_string(k) + " mat " + std::to_string(i) +
                               ": " + (nm != nullptr ? nm : "?");
            mods::log::info(line.c_str());
        }
    }
}

void ear_off(daAlink_c* link) {
    if (!g_earOn) {
        return;
    }
    J3DModel* models[MAX_MODELS];
    all_models(link, models);
    for (const EarEntry& e : g_ear) {
        bool alive = false;
        for (int k = 0; k < MAX_MODELS; ++k) {
            alive = alive || (models[k] == e.m);
        }
        if (!alive) {
            continue;
        }
        J3DModelData* d = e.m->getModelData();
        if (e.idx < d->getMaterialNum()) {
            d->getMaterialNodePointer(e.idx)->getColorBlock()->setCullMode(e.saved);
        }
    }
    g_ear.clear();
    g_earOn = false;
}

void ear_on(daAlink_c* link) {
    if (g_earOn) {
        return;
    }
    J3DModel* models[MAX_MODELS];
    all_models(link, models);
    for (int k = 0; k < MAX_MODELS; ++k) {
        if (models[k] == nullptr) {
            continue;
        }
        J3DModelData* d = models[k]->getModelData();
        const u16 n = d->getMaterialNum();
        for (u16 i = 0; i < n; ++i) {
            const char* nm = mat_name(d, i);
            if (nm == nullptr || std::strstr(nm, "al_ear") == nullptr) {
                continue;
            }
            J3DColorBlock* cb = d->getMaterialNodePointer(i)->getColorBlock();
            EarEntry e{models[k], i, cb->getCullMode()};
            g_ear.push_back(e);
            if (g_earMode == 0) {
                cb->setCullMode(0);
            } else if (g_earMode == 1) {
                cb->setCullMode(swap_cull(e.saved));
            }
        }
    }
    g_earOn = true;
    mods::log::info(g_ear.empty() ? "linkle_mirror: ear material NOT found"
                                  : "linkle_mirror: ear material found and adjusted");
}

// ---------------------------------------------------------------------------------------------
// Alignment: shift her position during her execute only, in her own frame, then put it back.
// Bo's hands follow her skeleton, so they follow the shifted model.

bool g_announced = false;
bool g_alignOn = false;
float g_alignDx = 0.0f;
float g_alignDy = 0.0f;
float g_alignDz = 0.0f;

void align_on(daAlink_c* link) {
    if (g_alignOn || (g_alignX == 0 && g_alignY == 0 && g_alignZ == 0)) {
        return;
    }
    const float ax = static_cast<float>(g_alignX) * 0.1f;
    const float ay = static_cast<float>(g_alignY) * 0.1f;
    const float az = static_cast<float>(g_alignZ) * 0.1f;
    const float rad = static_cast<float>(link->shape_angle.y) * (3.14159265f / 32768.0f);
    const float s = std::sin(rad);
    const float c = std::cos(rad);
    // forward = (sin, cos), right = (cos, -sin). If she slides the wrong way, flip the sign.
    g_alignDx = ax * c + az * s;
    g_alignDy = ay;
    g_alignDz = -ax * s + az * c;
    link->current.pos.x += g_alignDx;
    link->current.pos.y += g_alignDy;
    link->current.pos.z += g_alignDz;
    g_alignOn = true;
}

void align_off(daAlink_c* link) {
    if (!g_alignOn) {
        return;
    }
    link->current.pos.x -= g_alignDx;
    link->current.pos.y -= g_alignDy;
    link->current.pos.z -= g_alignDz;
    g_alignOn = false;
}

// ---------------------------------------------------------------------------------------------

HookAction on_wrestler_execute_pre(ModContext*, void*, void*, void*) {
    g_lastWrestlerTick = g_frame;

    // Live diagnostics:
    //   D-pad Up    : swap <-> culling OFF on the parts in cull_mask
    //   D-pad Down  : toggle the face bit (2) in the mask
        const bool up = mDoCPd_c::getHoldUp(PAD_1) != 0;
    const bool down = mDoCPd_c::getHoldDown(PAD_1) != 0;
    if (up && !g_prevUp) {
        g_cullNone = !g_cullNone;
        mods::log::info("linkle_mirror: cull mode toggled");
    }
    if (down && !g_prevDown) {
        g_padXor ^= 2;
        mods::log::info("linkle_mirror: face bit toggled");
    }
    g_prevUp = up;
    g_prevDown = down;
    return HOOK_CONTINUE;
}

// Flip before her execute so the skeleton (and Bo's hands, which attach to it) is computed mirrored.
HookAction on_link_execute_pre(ModContext*, void* args, void*, void*) {
    auto* link = mods::arg<daAlink_c*>(args, 0);
    if (should_mirror()) {
        set_mirrored(link, true);
        align_on(link);
    }
    return HOOK_CONTINUE;
}

// Leave mirrored through the draw. If the mod is switched off or sumo ends, put her back.
void on_link_execute_post(ModContext*, void* args, void*, void*) {
    auto* link = mods::arg<daAlink_c*>(args, 0);
    align_off(link);
    set_mirrored(link, should_mirror());
}

// The swap stays on for the whole sumo match (J3D draws are queued, so restoring right after the draw
// call could undo it before the GPU work runs). It is restored once she stops being mirrored.
HookAction on_link_draw_pre(ModContext*, void* args, void*, void*) {
    auto* link = mods::arg<daAlink_c*>(args, 0);
    g_lastLink = link;
    g_lastLinkFrame = g_frame;
    if (should_mirror()) {
        if (!g_announced) {
            g_announced = true;
            mods::log::info("linkle_mirror: mirroring is ACTIVE (draw hook running)");
        }
        log_names(link);
        set_mirrored(link, true);
        if (g_swapCull) {
            if (g_cullSwapped && (g_swappedMask != effective_mask() || g_swappedNone != cull_none_eff())) {
                ear_off(link);
                cull_swap_off(link);  // mask changed: undo, then redo with the new mask below
            }
            cull_swap_on(link);
            ear_on(link);
        } else {
            ear_off(link);
            cull_swap_off(link);
        }
    } else {
        ear_off(link);
        cull_swap_off(link);
        g_announced = false;
    }
    return HOOK_CONTINUE;
}

void on_link_draw_post(ModContext*, void*, void*, void*) {}

ModResult register_int(const char* name, int64_t def, ConfigVarHandle* out) {
    ConfigVarDesc d = CONFIG_VAR_DESC_INIT;
    d.name = name;
    d.type = CONFIG_VAR_INT;
    d.default_int = def;
    return svc_config->register_var(mod_ctx, &d, out);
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
        register_bool("swap_cull", true, &g_varCull) != MOD_OK ||
        register_bool("cull_none", false, &g_varCullNone) != MOD_OK ||
        register_int("cull_mask", 9, &g_varMask) != MOD_OK ||
        register_int("face_axis", 2, &g_varFaceAxis) != MOD_OK ||
        register_int("hand_axis", 2, &g_varHandAxis) != MOD_OK ||
        register_int("boot_axis", 0, &g_varBootAxis) != MOD_OK ||
        register_int("ear_mode", 0, &g_varEarMode) != MOD_OK ||
        register_int("align_x", 30, &g_varAlignX) != MOD_OK ||
        register_int("align_y", 0, &g_varAlignY) != MOD_OK ||
        register_int("align_z", 0, &g_varAlignZ) != MOD_OK)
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
    // Mods can be disabled/reloaded at runtime: undo what we changed on her so nothing stays flipped.
    if (g_lastLink != nullptr && static_cast<uint32_t>(g_frame - g_lastLinkFrame) <= 3) {
        align_off(g_lastLink);
        ear_off(g_lastLink);
        cull_swap_off(g_lastLink);
        set_mirrored(g_lastLink, false);
    }
    mods::log::info("linkle_mirror unloaded");
    return MOD_OK;
}
}
