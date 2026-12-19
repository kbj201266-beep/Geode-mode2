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
    bool g_inj = false;      // the autoclicker's own press is running (the CPS top right only counts YOUR clicks)
    struct Inj {
        Inj() { g_inj = true; }
        ~Inj() { g_inj = false; }
    };
}
void reset() { g_down = false; }
bool injecting() { return g_inj; }

void onStep(GJBaseGameLayer* l) {
    auto& c = Cfg::get();
    auto pl = PlayLayer::get();
    bool run = c.autoclicker && pl && static_cast<GJBaseGameLayer*>(pl) == l && !pl->m_isPaused &&
               !pl->m_hasCompletedLevel && pl->m_player1 && !pl->m_player1->m_isDead && !counter::isCounting() &&
               !counter::botPlaying() && !bot::searching();
    bool dual = pl && pl->m_gameState.m_isDualMode;
    Inj inj;
    if (!run) {
        if (g_down && l) {                       // switched off while holding: let go
            g_down = false;
            l->handleButton(false, 1, true);
            if (dual) l->handleButton(false, 1, false);
        }
        return;
    }
    float tps = c.currentTps();
    // at most one press and one release per 2 ticks (240 TPS: 120 clicks per second)
    float cps = std::clamp(c.cps, 1.f, tps / 2.f);
    int frame = std::max(0, counter::tickOf(pl));      // real ticks (GD's progress counter goes up 2 per tick)
    // v2.0.9: exactly CPS clicks per second, also when a click is not a whole number of ticks (100 CPS at 240
    // TPS = 2.4 ticks per click: before, it was rounded to 2 ticks = 120 CPS). Each click: held for the first half.
    double phase = std::fmod(static_cast<double>(frame) * static_cast<double>(cps) / static_cast<double>(tps), 1.0);
    bool want = phase < 0.5;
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
               counter::botPlaying() || counter::isCounting() || bot::searching();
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
    add(bot::searching(), "Pathfinder v2");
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
    double g_acc = 0.0;
    // Physics updates per rendered frame: no fixed small cap any more (TPS has no upper limit). Hooks.cpp
    // stops a frame's updates after ~14 ms instead, so even a huge TPS never freezes the game - it then simply
    // runs slower than real time (the device cannot do more steps per second).
    constexpr int kMaxUpdates = 200000;
    int g_stepCount = 0;
    float g_tps = 0.f;
    std::chrono::steady_clock::time_point g_t0 = std::chrono::steady_clock::now();
    bool g_levelStarted = false;     // the level has started (startGame ran), set by Hooks.cpp

    float userSpeed() {
        auto& c = Cfg::get();
        return c.speedhack ? std::clamp(c.speed, 0.01f, 10.f) : 1.f;
    }

    // The speedhack only acts while a level is really being played: not in menus, not while paused,
    // not on the level-complete screen, and not while you are dead - the death effect and the wait until the
    // respawn run at normal speed. Also at normal speed:
    //  - the screen when you enter a level: the scene change (fade) and the level loading / waiting to start
    //    (before, the speedhack already applied there, so entering a level was slow or fast with it)
    //  - a reset (R, restart, respawn): until the level runs again (GD's short pause after every reset)
    float levelSpeed() {
        auto pl = PlayLayer::get();
        if (!pl || pl->m_isPaused || pl->m_hasCompletedLevel || pl->m_levelEndAnimationStarted) return 1.f;
        auto scene = CCDirector::get()->getRunningScene();
        if (!scene || typeinfo_cast<CCTransitionScene*>(scene)) return 1.f;     // entering / leaving: fade
        if (!(g_levelStarted || pl->m_started)) return 1.f;                      // loading / waiting to start
        if (pl->m_resumeTimer > 0) return 1.f;                                   // just reset (R, restart)
        if ((pl->m_player1 && pl->m_player1->m_isDead) || (pl->m_player2 && pl->m_player2->m_isDead)) return 1.f;
        return userSpeed();
    }
}

// Speedhack = every frame's delta time is multiplied (CCScheduler::update hook in Hooks.cpp). Reapplied every
// frame, so it keeps working after GD resets things, and combines with the counting speed.
float factor() { return levelSpeed() * counter::speedFactor(); }

void levelStarted(bool started) { g_levelStarted = started; }

void updatePitch() {
    float p = levelSpeed();
    bool need = p != 1.f || g_lastPitch != 1.f;     // songs create new channels, so keep reapplying while != 1
    g_lastPitch = p;
    if (!need) return;
    if (auto fmod = FMODAudioEngine::sharedEngine()) {
        if (fmod->m_backgroundMusicChannel) fmod->m_backgroundMusicChannel->setPitch(p);
    }
}

// Old Physical TPS planner - NOT used any more. It called update() several times per frame with dt = 1/TPS, but
// GD rounds every update to whole 1/240 s ticks, so the physics stayed at 240 TPS. Physical TPS now lives in
// Hooks.cpp (GJBaseGameLayer::update / getModifiedDelta): one update per tick, each exactly one step of 1/TPS.
int planSteps(float dt, float& step) {
    float tps = Cfg::get().tps;
    if (!std::isfinite(tps)) tps = 240.f;
    step = 1.f / std::max(tps, 240.f);
    g_acc += dt;
    double want = g_acc / step;
    if (want > kMaxUpdates) { g_acc = 0.0; return kMaxUpdates; }
    int n = static_cast<int>(want);
    g_acc -= n * static_cast<double>(step);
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
    if (counter::isCounting() || bot::searching()) return;     // (thousands of respawns: no music seeking)
    double t = pl->m_gameState.m_levelTime;
    double offset = pl->m_levelSettings ? pl->m_levelSettings->m_songOffset : 0.0;
    unsigned ms = static_cast<unsigned>(std::max(0.0, (t + offset) * 1000.0));
    FMODAudioEngine::sharedEngine()->setMusicTimeMS(ms, true, 0);
}
}

// Layout mode: the same rules as Make Layout in the editor (EditorLayout.cpp) - only nothing is deleted: the level
// is changed while it is open, and turning the switch off brings the objects back.
//  - background, ground and middleground are the default blue, the ground line white
//  - EVERY object without a hitbox is hidden (decoration, "no touch" objects, text, particles...) - except special
//    blocks like the D block and the blue / orange teleport portals (objinfo in Common.hpp, the same rule as Make
//    Layout)
//  - every object with a hitbox is solid white - also see-through, hidden and invisible blocks. GD gives objects
//    their color and opacity while the level runs, so the GameObject hooks (Hooks.cpp) turn that color into white
//    and the opacity into full opacity. No glow, no fading at the screen edges, no enter effects.
//  - every color-changing trigger (color, old color triggers, pulse, gradient, area / enter tint, background /
//    ground / middleground change), the see-through triggers (alpha, area / enter fade) and the shader and shake
//    triggers do nothing
// The object loop only runs when the setting actually changed (or a new level opened), never on every death.
// Turning it off restores the objects; their own colors come back with the next restart.
namespace kt::layout {
namespace {
    constexpr int kWhite = 1011;
    constexpr ccColor3B kBg{40, 125, 255};       // GD's default background blue (also the middleground)
    constexpr ccColor3B kGround{0, 102, 255};    // GD's default ground blue
    constexpr ccColor3B kWhiteColor{255, 255, 255};
    struct Orig {
        bool hide;
        bool invisible;
        bool glow;
        bool noGlow;
        bool dontFade;
        bool dontEnter;
        bool ignoreFade;
        bool ignoreEnter;
        int base;
        int detail;
    };
    PlayLayer* g_owner = nullptr;
    bool g_applied = false;
    std::unordered_map<GameObject*, Orig> g_orig;

    // hidden in layout mode: every visible object without a hitbox (only the teleport portals stay)
    bool isDeco(GameObject* o) {
        return !objinfo::keepInLayout(o);
    }
    // what stays on screen (not the level's invisible logic: triggers, collision blocks, start positions)
    bool shown(GameObject* o) {
        return !isDeco(o) && !o->m_isTrigger && o->m_objectType != GameObjectType::CollisionObject &&
               o->m_objectID != 31;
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
    // an object of the open level while layout mode is on (not the players, not the pathfinder's dummy)
    bool levelObject(GameObject* o) {
        return g_applied && g_owner && o && o->m_objectID > 0 && o != g_owner->m_player1 &&
               o != g_owner->m_player2;
    }
    // one of the objects layout mode changed when it was switched on (practice checkpoints and other objects GD
    // makes later are never touched)
    bool changed(GameObject* o) {
        return g_orig.find(o) != g_orig.end();
    }
}

// The GameObject hooks (Hooks.cpp) ask these whenever GD colors / fades / shows an object.
bool whiteObject(GameObject* o) {
    return levelObject(o) && whitened(o) && changed(o);
}
unsigned char objectOpacity(GameObject* o, unsigned char opacity) {
    if (!levelObject(o) || !whitened(o) || !changed(o)) return opacity;
    // switched off by a toggle trigger, broken or collected: GD may hide it this way - leave that alone
    if (o->m_isGroupDisabled || o->m_isDisabled || o->m_isDisabled2) return opacity;
    switch (o->m_objectType) {
        case GameObjectType::SecretCoin:
        case GameObjectType::UserCoin:
        case GameObjectType::Collectible:
        case GameObjectType::Breakable:
            return opacity > 0 ? 255 : 0;      // solid, but still allowed to vanish when collected / broken
        default:
            return 255;                        // see-through, fading and invisible blocks: solid
    }
}
bool hideObject(GameObject* o) {
    return levelObject(o) && isDeco(o) && changed(o);
}

// Called by the trigger hooks (Hooks.cpp) whenever a trigger fires. In layout mode the triggers that change
// colors / opacity, the shader and the shake triggers do nothing - they stay in the level, they just have no
// effect. (They used to be left out of the level while it loaded. GD still kept pointers to the left-out objects
// - groups, linked objects, portals - and big custom levels crashed right when they were entered.)
bool blockTrigger(GameObject* o) {
    if (!Cfg::get().layoutMode || !o) return false;
    if (o->m_objectID >= 2904 && o->m_objectID <= 2924) return true;     // shader triggers (grayscale, hue...)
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
        case 1520:                                          // shake trigger
            return true;
        default: return false;
    }
}

// Called by the PlayLayer::updateColor hook (every color change of the level goes through it).
// Returns false to ignore the change.
bool filterColor(int colorID, ccColor3B& color, float& fadeTime, int& copyID) {
    if (!Cfg::get().layoutMode) return true;
    switch (colorID) {
        case 1000: case 1013: case 1014: color = kBg; break;         // background, middleground 1 / 2
        case 1001: case 1009: color = kGround; break;                // ground 1 / ground 2
        case 1002: case 1003: case 1004: color = kWhiteColor; break; // ground line, 3D line, object
        default: return false;                                       // every other color trigger does nothing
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
    // switched in the menu while the level is already running (not the first call when the level opens)
    bool running = g_owner == pl;
    if (!running) {
        g_owner = pl;
        g_orig.clear();
        g_applied = false;
    }
    bool on = Cfg::get().layoutMode;
    if (on) {
        // background / ground / middleground blue and the ground line white right away (cheap: a few channels)
        for (int id : {1000, 1001, 1009, 1013, 1014, 1002, 1003, 1004}) {
            ccColor3B col = kWhiteColor;
            if (id == 1000 || id == 1013 || id == 1014) col = kBg;
            else if (id == 1001 || id == 1009) col = kGround;
            ccHSVValue hsv{};
            pl->updateColor(col, 0.f, id, false, 1.f, hsv, 0, false, nullptr, 0, 0);
        }
    }
    if (on == g_applied) return;           // objects already done: no work at all
    if (!pl->m_objects) return;
    g_applied = on;                        // from here on the GameObject hooks follow the switch

    for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
        if (!obj || obj->m_isTrigger) continue;          // triggers are never touched (some just do nothing)
        bool deco = isDeco(obj);
        bool show = !deco && shown(obj);
        if (!deco && !show) continue;                    // collision blocks, start positions
        auto it = g_orig.find(obj);
        if (it == g_orig.end()) {
            if (!on) continue;
            Orig saved{obj->m_isHide,
                       obj->m_isInvisibleBlock,
                       obj->m_glowSprite ? obj->m_glowSprite->isVisible() : false,
                       obj->m_hasNoGlow,
                       obj->m_isDontFade,
                       obj->m_isDontEnter,
                       obj->m_ignoreFade,
                       obj->m_ignoreEnter,
                       obj->m_baseColor ? obj->m_baseColor->m_colorID : 0,
                       obj->m_detailColor ? obj->m_detailColor->m_colorID : 0};
            it = g_orig.emplace(obj, saved).first;
        }
        Orig const& o = it->second;
        // back to the original first, then apply whatever is on now
        obj->m_isHide = o.hide;
        obj->m_isInvisibleBlock = o.invisible;
        obj->m_hasNoGlow = o.noGlow;
        obj->m_isDontFade = o.dontFade;
        obj->m_isDontEnter = o.dontEnter;
        obj->m_ignoreFade = o.ignoreFade;
        obj->m_ignoreEnter = o.ignoreEnter;
        if (obj->m_baseColor) obj->m_baseColor->m_colorID = o.base;
        if (obj->m_detailColor) obj->m_detailColor->m_colorID = o.detail;
        if (obj->m_glowSprite) obj->m_glowSprite->setVisible(o.glow);
        if (!on) continue;

        if (deco) {
            obj->m_isHide = true;
            obj->setVisible(false);
            if (obj->m_glowSprite) obj->m_glowSprite->setVisible(false);
            continue;
        }
        if (whitened(obj)) {
            // see-through / hidden / invisible blocks become solid white: the white channel 1011 is always fully
            // opaque, and the hooks turn every color GD gives this object into white and its opacity into full
            obj->m_isHide = false;
            obj->m_isInvisibleBlock = false;
            if (obj->m_baseColor) obj->m_baseColor->m_colorID = kWhite;
            if (obj->m_detailColor) obj->m_detailColor->m_colorID = kWhite;
            // switched on while the level runs: the blocks on screen turn white at once, not only when GD colors
            // them the next time (when the level opens, GD colors every block anyway as it comes on screen)
            if (running && obj->getParent() && obj->isVisible()) {
                obj->setObjectColor(kWhiteColor);
                obj->setChildColor(kWhiteColor);
                obj->setOpacity(obj->getOpacity());
            }
        }
        // like Make Layout: no glow, no fading at the screen edges, no enter effects
        obj->m_hasNoGlow = true;
        if (obj->m_glowSprite) obj->m_glowSprite->setVisible(false);
        obj->m_isDontFade = true;
        obj->m_ignoreFade = true;
        obj->m_isDontEnter = true;
        obj->m_ignoreEnter = true;
    }
    if (!on) g_orig.clear();
}

// every frame: a change of the switch is applied right away (cheap: nothing happens when nothing changed)
void refresh(PlayLayer* pl) {
    if (g_owner != pl || Cfg::get().layoutMode != g_applied) apply(pl);
}
}
