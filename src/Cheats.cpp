// noclip, speedhack + physical TPS, practice music sync, layout mode.
#include "Common.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_map>

using namespace geode::prelude;

// Noclip: accuracy (ticks without a hit), deaths (every time you run INTO something - staying inside a spike is
// one death, not one per tick), and on every death the screen flashes red.
namespace kt::noclip {
namespace {
    int g_steps = 0, g_bad = 0, g_deaths = 0;
    bool g_hitThisStep = false, g_hitLastStep = false;
    std::chrono::steady_clock::time_point g_lastHit{};
    bool g_everHit = false;
}
void onHit() {
    if (!g_hitThisStep && !g_hitLastStep) {
        ++g_deaths;
        hud::noclipFlash();
    }
    g_hitThisStep = true;
    g_lastHit = std::chrono::steady_clock::now();
    g_everHit = true;
}
void onStep() {
    ++g_steps;
    if (g_hitThisStep) ++g_bad;
    g_hitLastStep = g_hitThisStep;
    g_hitThisStep = false;
}
float accuracy() { return g_steps ? 100.f * (1.f - static_cast<float>(g_bad) / g_steps) : 100.f; }
int deaths() { return g_deaths; }
bool flashing() {
    if (!g_everHit || !Cfg::get().noclip) return false;
    return std::chrono::steady_clock::now() - g_lastHit < std::chrono::milliseconds(100);
}
void reset() {
    g_steps = g_bad = g_deaths = 0;
    g_hitThisStep = g_hitLastStep = false;
    g_everHit = false;
}
}

// Autoclicker: while a level is being played it presses and releases by itself, CPS times per second (each
// click is held for half of its period). It works on physics ticks, so it is exact and the same at any FPS or
// speedhack. Off while paused, while dead, while the window counter runs and while the bot plays.
namespace kt::autoclick {
namespace {
    bool g_down = false;
}
void reset() { g_down = false; }

void onStep(GJBaseGameLayer* l) {
    auto& c = Cfg::get();
    auto pl = PlayLayer::get();
    bool run = c.autoclicker && pl && static_cast<GJBaseGameLayer*>(pl) == l && !pl->m_isPaused &&
               !pl->m_hasCompletedLevel && pl->m_player1 && !pl->m_player1->m_isDead && !counter::isCounting() &&
               !counter::botPlaying();
    bool dual = pl && pl->m_gameState.m_isDualMode;
    if (!run) {
        if (g_down && l) {                       // switched off while holding: let go
            g_down = false;
            l->handleButton(false, 1, true);
            if (dual) l->handleButton(false, 1, false);
        }
        return;
    }
    float tps = c.currentTps();
    float cps = std::clamp(c.cps, 1.f, tps / 2.f);
    int period = std::max(2, static_cast<int>(std::lround(tps / cps)));
    int frame = counter::tickOf(pl);        // real ticks (GD's progress counter goes up 2 per tick)
    bool want = (frame % period) < period / 2;
    if (want == g_down) return;
    g_down = want;
    l->handleButton(want, 1, true);
    if (dual) l->handleButton(want, 1, false);
}
}

// Safe mode: as soon as any tool is used during an attempt, that attempt becomes a "test" run (like a start
// position): no new best, no completion, nothing submitted. Before, only noclip / speedhack / TPS were checked
// and only when the level was completed - a new best on death was still saved.
namespace kt::safe {
namespace {
    bool g_tainted = false;
    bool g_origTest = false;       // the level's own test mode (start position) - put back on a clean attempt
    PlayLayer* g_owner = nullptr;

    bool toolsOn() {
        auto& c = Cfg::get();
        return c.noclip || (c.speedhack && c.speed != 1.f) || (c.tpsBypass && c.tps != 240.f) || c.hitboxes ||
               c.playerHitbox || c.hitboxTrail || c.hitborders || c.pathfinder || c.layoutMode || c.autoclicker ||
               counter::botPlaying() || counter::isCounting();
    }
}

// Auto Safe Mode: once a tool was on during an attempt, the attempt stays unsaved even if you turn the tool
// off again (noclip to the middle, then off = still not saved). Only a new attempt starts clean.
void check(PlayLayer* pl) {
    if (!pl) return;
    if (!g_tainted) {
        if (!Cfg::get().safeMode || !toolsOn()) return;
        g_tainted = true;
    }
    pl->m_isTestMode = true;
}

std::string toolsOnList() {
    auto& c = Cfg::get();
    std::string s;
    auto add = [&](bool on, char const* name) {
        if (!on) return;
        if (!s.empty()) s += ", ";
        s += name;
    };
    add(c.noclip, "Noclip");
    add(c.speedhack && c.speed != 1.f, "Speedhack");
    add(c.tpsBypass && c.tps != 240.f, "Physical TPS");
    add(c.autoclicker, "Autoclicker");
    add(c.hitboxes, "Hitboxes");
    add(c.playerHitbox, "Player hitbox");
    add(c.hitboxTrail, "Hitbox trail");
    add(c.hitborders, "Hitborders");
    add(c.pathfinder, "Pathfinder");
    add(c.layoutMode, "Layout mode");
    add(counter::botPlaying(), "Bot playback");
    return s;
}

void onAttemptStart(PlayLayer* pl, bool newLevel) {
    if (!pl) return;
    if (newLevel || g_owner != pl) {
        g_owner = pl;
        g_origTest = pl->m_isTestMode;
    } else if (g_tainted) {
        pl->m_isTestMode = g_origTest;
    }
    g_tainted = false;
    check(pl);
}

bool tainted() { return g_tainted; }

// Auto Safe Mode, at the source: the game's own "save percentage" / "level completed" / rewards are refused for
// an attempt that used a tool. Before, only test mode was switched on - the game still saved a new best in some
// cases (deaths, practice, restarts).
bool blockSaves() {
    if (!Cfg::get().safeMode) return false;
    auto pl = PlayLayer::get();
    if (!pl) return false;
    if (!g_tainted) check(pl);      // a tool switched on just now also counts
    return g_tainted;
}
}

namespace kt::speed {
namespace {
    float g_lastPitch = -1.f;
    float g_acc = 0.f;
    constexpr int kMaxUpdates = 40;      // physics updates per rendered frame (keeps slow devices alive)
    int g_stepCount = 0;
    float g_tps = 0.f;
    std::chrono::steady_clock::time_point g_t0 = std::chrono::steady_clock::now();

    float userSpeed() {
        auto& c = Cfg::get();
        return c.speedhack ? std::clamp(c.speed, 0.01f, 10.f) : 1.f;
    }

    // The speedhack only acts while a level is really being played: not in menus, not while paused,
    // not on the level-complete screen, and not while you are dead - the death effect and the wait until the
    // respawn run at normal speed.
    float levelSpeed() {
        auto pl = PlayLayer::get();
        if (!pl || pl->m_isPaused || pl->m_hasCompletedLevel || pl->m_levelEndAnimationStarted) return 1.f;
        if ((pl->m_player1 && pl->m_player1->m_isDead) || (pl->m_player2 && pl->m_player2->m_isDead)) return 1.f;
        return userSpeed();
    }
}

// Speedhack = every frame's delta time is multiplied (CCScheduler::update hook in Hooks.cpp). Reapplied every
// frame, so it keeps working after GD resets things, and combines with the counting speed.
float factor() { return levelSpeed() * counter::speedFactor(); }

void updatePitch() {
    float p = levelSpeed();
    bool need = p != 1.f || g_lastPitch != 1.f;     // songs create new channels, so keep reapplying while != 1
    g_lastPitch = p;
    if (!need) return;
    if (auto fmod = FMODAudioEngine::sharedEngine()) {
        if (fmod->m_backgroundMusicChannel) fmod->m_backgroundMusicChannel->setPitch(p);
    }
}

// Physical TPS (240..1000). GD already splits every update into 1/240 s steps, so the way to change the tick
// rate is to call the game's own update() several times per frame with a small fixed dt = 1/TPS (one physics
// step each). Hooking getModifiedDelta alone breaks time-warp physics.
// Below 240 TPS the game itself splits again into 1/240 steps, so lower values are not supported.
int planSteps(float dt, float& step) {
    step = 1.f / std::clamp(Cfg::get().tps, 240.f, 2000.f);
    g_acc += dt;
    int n = static_cast<int>(g_acc / step);
    if (n > kMaxUpdates) { n = kMaxUpdates; g_acc = 0.f; }
    else g_acc -= n * step;
    return n;
}

void onStep() {
    ++g_stepCount;
    auto now = std::chrono::steady_clock::now();
    float el = std::chrono::duration<float>(now - g_t0).count();
    if (el >= 1.f) {
        g_tps = g_stepCount / el;
        g_stepCount = 0;
        g_t0 = now;
    }
}
float measuredTps() { return g_tps; }
}

namespace kt::practice {
// Native GD restarts the song from the level start after a checkpoint respawn. This seeks it to where the
// player actually is: the level time restored from the checkpoint, plus the song start offset.
void sync(PlayLayer* pl) {
    if (!Cfg::get().practiceSync || !pl->m_isPracticeMode || !pl->m_player1) return;
    if (counter::isCounting()) return;
    double t = pl->m_gameState.m_levelTime;
    double offset = pl->m_levelSettings ? pl->m_levelSettings->m_songOffset : 0.0;
    unsigned ms = static_cast<unsigned>(std::max(0.0, (t + offset) * 1000.0));
    FMODAudioEngine::sharedEngine()->setMusicTimeMS(ms, true, 0);
}
}

// Layout mode:
//  - background and ground are the default blue and stay that way (color triggers are ignored),
//  - EVERY object without a hitbox is hidden (decoration, "no touch" objects, text, particles...) - except
//    special blocks like the D block and the blue / orange teleport portals (the same rule as Make Layout in the
//    editor, objinfo in Common.hpp),
//  - every object with a hitbox is white - also hidden / invisible blocks - and has no glow.
// The object loop only runs when the setting actually changed (or a new level opened), never on every death.
// Turning it off restores the objects; the colors come back with the next restart.
namespace kt::layout {
namespace {
    constexpr int kWhite = 1011;
    constexpr ccColor3B kBg{40, 125, 255};       // GD's default background blue
    constexpr ccColor3B kGround{0, 102, 255};    // GD's default ground blue
    struct Orig {
        bool hide;
        bool invisible;
        int base;
        int detail;
        bool glow;
    };
    PlayLayer* g_owner = nullptr;
    bool g_applied = false;
    std::unordered_map<GameObject*, Orig> g_orig;

    // hidden in layout mode: every visible object without a hitbox (only the teleport portals stay)
    bool isDeco(GameObject* o) {
        return !objinfo::keepInLayout(o);
    }
    // turned white in layout mode (blocks, spikes, orbs, pads, portals...). The teleport portals keep their
    // blue / orange (so entrance and exit can be told apart); triggers are never touched.
    bool whitened(GameObject* o) {
        if (isDeco(o) || o->m_isTrigger || objinfo::isTeleportPortal(o) || objinfo::isSpecialBlock(o)) return false;
        switch (o->m_objectType) {
            case GameObjectType::Decoration:
            case GameObjectType::Modifier:
            case GameObjectType::CollisionObject:
            case GameObjectType::EnterEffectObject:
            case GameObjectType::Special: return false;
            default: return true;
        }
    }
}

// Called by the trigger hooks (Hooks.cpp) whenever a trigger fires. In layout mode the triggers that change
// colors / opacity do nothing - they stay in the level, they just have no effect.
// (They used to be left out of the level while it loaded. GD still kept pointers to the left-out objects -
// groups, linked objects, portals - and big custom levels crashed right when they were entered.)
bool blockTrigger(GameObject* o) {
    if (!Cfg::get().layoutMode || !o) return false;
    switch (o->m_objectID) {
        case 899:                                           // color trigger
        case 29: case 30: case 104: case 105: case 221:     // old color triggers (BG, G, line, obj, col 1)
        case 717: case 718: case 743: case 744:             // old color triggers (col 2-4, 3DL)
        case 900: case 915:                                 // G2 / line color triggers
        case 1006:                                          // pulse trigger
        case 1007:                                          // alpha trigger (would make blocks invisible)
        case 2903:                                          // gradient trigger
        case 3029: case 3030: case 3031:                    // BG / G / MG change triggers
        case 3010: case 3015: case 3021:                    // area tint, edit area tint, enter tint
        case 3009: case 3014: case 3020:                    // area fade, edit area fade, enter fade (see-through)
            return true;
        default: return false;
    }
}

// Called by the PlayLayer::updateColor hook (every color change of the level goes through it).
// Returns false to ignore the change.
bool filterColor(int colorID, ccColor3B& color, float& fadeTime, int& copyID) {
    if (!Cfg::get().layoutMode) return true;
    switch (colorID) {
        case 1000: color = kBg; break;                 // background
        case 1001: case 1009: color = kGround; break;  // ground 1 / ground 2
        default: return false;                         // every other color trigger does nothing
    }
    fadeTime = 0.f;
    copyID = 0;
    return true;
}

// A new level can be created at the same memory address as the previous one, so "is this the same level"
// cannot be judged by the pointer alone: forget everything whenever a level is left or entered.
void reset() {
    g_owner = nullptr;
    g_applied = false;
    g_orig.clear();
}

void apply(PlayLayer* pl) {
    if (g_owner != pl) {
        g_owner = pl;
        g_orig.clear();
        g_applied = false;
    }
    bool any = Cfg::get().layoutMode;
    if (any) {
        // set background and ground to blue right away (cheap: three channels)
        for (int id : {1000, 1001, 1009}) {
            ccColor3B col = id == 1000 ? kBg : kGround;
            ccHSVValue hsv{};
            pl->updateColor(col, 0.f, id, false, 1.f, hsv, 0, false, nullptr, 0, 0);
        }
    }
    if (any == g_applied) return;          // objects already done: no work at all
    if (!pl->m_objects) return;
    bool hideDeco = any, white = any, noGlow = any;

    for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
        if (!obj) continue;
        bool deco = isDeco(obj), solid = whitened(obj);
        if (!deco && !solid) continue;
        if (!g_orig.count(obj)) {
            if (!any) continue;
            g_orig[obj] = {obj->m_isHide, obj->m_isInvisibleBlock,
                           obj->m_baseColor ? obj->m_baseColor->m_colorID : 0,
                           obj->m_detailColor ? obj->m_detailColor->m_colorID : 0,
                           obj->m_glowSprite ? obj->m_glowSprite->isVisible() : false};
        }
        auto& o = g_orig[obj];
        // back to the original first, then apply whatever is on now
        obj->m_isHide = o.hide;
        obj->m_isInvisibleBlock = o.invisible;
        if (obj->m_baseColor) obj->m_baseColor->m_colorID = o.base;
        if (obj->m_detailColor) obj->m_detailColor->m_colorID = o.detail;
        if (obj->m_glowSprite) obj->m_glowSprite->setVisible(o.glow);

        if (hideDeco && deco) {
            obj->m_isHide = true;
            obj->setVisible(false);
        }
        if (white && solid) {
            // white channel 1011 is always fully opaque, so blocks that were see-through become visible too
            obj->m_isHide = false;
            obj->m_isInvisibleBlock = false;
            if (obj->m_baseColor) obj->m_baseColor->m_colorID = kWhite;
            if (obj->m_detailColor) obj->m_detailColor->m_colorID = kWhite;
        }
        if (noGlow && obj->m_glowSprite) obj->m_glowSprite->setVisible(false);
    }
    if (!any) g_orig.clear();
    g_applied = any;
}

// every frame: a change of the switch is applied right away (cheap: nothing happens when nothing changed)
void refresh(PlayLayer* pl) {
    if (g_owner != pl || Cfg::get().layoutMode != g_applied) apply(pl);
}
}
