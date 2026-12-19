// Pathfinder: steps a dummy copy of the player forward twice - once holding, once released - and draws both
// trajectories (green = hold, red = release).
//
// The dummy is an exact copy of the real player (every physics field, see PlayerState.hpp) and uses the game's
// own collision, so it reacts to blocks, slopes, pads, orbs, speed / gravity / size portals like the real player
// would - the line goes on through them (an orb is used by the hold line, the released line flies through it).
// Nothing of that reaches the real level or YOU (v1.10.12 - v1.10.15):
//   - v1.10.15: the game applies some of what the dummy touches to the level's real players: a speed portal
//     sets BOTH players' speed (so you sped up / slowed down while the dummy was still ahead of you), gravity /
//     size / reverse go through the players too, and orbs / pads / portals are written into the level's
//     "activated objects" list and fire the level's event triggers (orb / pad / portal events). Now:
//       * while the dummy runs, only the dummy can change: a speed / gravity / size / reverse change for a real
//         player is blocked (a speed change goes to the dummy instead, so its line follows the speed portal)
//       * your players' whole physics state is saved before and put back after, whatever the game did
//       * the level's activated-objects list, event counts, speed state and collision-block memory are saved
//         and put back; event triggers do not fire for the dummy at all (Hooks.cpp)
//   - the dummy's own trails and particles live in a layer that is never visible (g_hideLayer)
//   - while the dummy runs, every effect of the things it uses is switched off in Hooks.cpp: the orb's circle,
//     the pad's bump effect, portal circles and shine, dash effects, camera shake, the jump counter. Before
//     (up to v1.10.10) these effects really played when the dummy reached an orb / pad / portal, so they lit up
//     while you were only getting close to them.
//   - objects' "activated" flags (orb / pad used) and the level's last-portal memory are saved before and put
//     back after, so the real player can always use them.
//   - portals that change the whole level (game mode, dual, mirror, teleport: they move the ground and camera
//     in code that cannot be switched off) end the line, the line stops there.
//   - coins, keys, touch triggers and the toggle orb are ignored (they would be collected / fired).
//   - breakable blocks act as normal blocks (they would break).
//
// Speed: the dummy only runs while the line is on screen (it stops at the screen edge - the rest would not be
// seen), and the lines are worked out every second frame - every third / fourth when that takes long on the
// device (v1.10.18), drawn with one segment per 2 ticks.
//
// GD's physics works in "60 fps frame" units: one 240 TPS tick is dt = 0.25.
#include "Common.hpp"
#include "PlayerState.hpp"
#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <vector>

using namespace geode::prelude;

namespace kt::path {

namespace {
    constexpr float kTick = 0.25f;
    bool g_sim = false;
    bool g_simDead = false;
    PlayerObject* g_fake = nullptr;
    PlayLayer* g_owner = nullptr;
    // The dummy's own trails and particles (wave trail, ship fire, landing dust...) are put into the layer it is
    // made with. Before, that was the level's object layer, so they could show along the predicted path; now it
    // is this layer, which is never visible.
    CCLayer* g_hideLayer = nullptr;
    CCDrawNode* g_node = nullptr;
    std::vector<CCPoint> g_hold, g_free;
    unsigned g_frame = 0;
    int g_every = 2;          // the lines are worked out every g_every-th frame (2..4, see update)
    float g_costMs = 0.f;     // how long that takes (smoothed)

    // every object that is not a plain block / slope / spike / decoration, sorted by x
    std::vector<GameObject*> g_inter;
    unsigned g_count = 0;
    bool g_built = false;

    // Everything the preview can change on a real object. Orbs, pads and portals remember that they were used
    // (m_activated / m_activatedByPlayer1/2): all of it is put back after the preview.
    struct Saved {
        GameObject* obj;
        EnhancedGameObject* enh;      // null for plain objects
        GameObjectType type;
        bool activated, disabled, disabled2;
        bool enhActivated, byP1, byP2;
    };
    std::vector<Saved> g_saved;
    // portals that change the whole level, inside the preview range: the line ends where the dummy reaches one
    std::vector<GameObject*> g_enders;

    // your players as they were before the preview (put back after it, see restorePlayer)
    PState g_keep1, g_keep2;
    // like loadPlayer, but never touches "dead" (player 2 may be dead in dual while player 1 lives)
    void restorePlayer(PlayerObject* p, PState const& st) {
        if (!p || !st.valid) return;
#define X(f) p->f = st.f;
        KT_PLAYER_FIELDS(X)
#undef X
        p->setPosition(st.pos);
        p->setRotation(st.rot);
    }
    // The game gives a speed portal's speed to the level's real players (both of them), not to the dummy that
    // touched it. The dummy takes that speed (its line follows the portal), you keep yours.
    void takeSpeed(PlayerObject* real, PState const& keep) {
        if (!real || !keep.valid || !g_fake) return;
        if (real->m_playerSpeed != keep.m_playerSpeed) {
            g_fake->m_playerSpeed = real->m_playerSpeed;
            real->m_playerSpeed = keep.m_playerSpeed;
        }
    }

    bool isBlock(GameObjectType t) {
        switch (t) {
            case GameObjectType::Solid:
            case GameObjectType::Slope:
            case GameObjectType::Hazard:
            case GameObjectType::AnimatedHazard:
            case GameObjectType::Decoration: return true;
            default: return false;
        }
    }

    void ensureCache(PlayLayer* pl) {
        unsigned n = pl->m_objects ? pl->m_objects->count() : 0;
        if (g_built && n == g_count) return;
        g_built = true;
        g_count = n;
        g_inter.clear();
        if (!pl->m_objects) return;
        for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (obj && !isBlock(obj->m_objectType)) g_inter.push_back(obj);
        }
        std::sort(g_inter.begin(), g_inter.end(),
                  [](GameObject* a, GameObject* b) { return a->getPositionX() < b->getPositionX(); });
    }

    // portals that change the whole level (ground position, dual screen, mirror, teleport): the line ends there
    bool endsPreview(GameObject* o) {
        if (objinfo::isTeleportPortal(o)) return true;
        switch (o->m_objectID) {
            case 12: case 13: case 47: case 111: case 660: case 745: case 1331: case 1933:   // gamemodes
            case 286: case 287:                                                              // dual
            case 45: case 46:                                                                // mirror
            case 3027:                                                                       // teleport orb
                return true;
            default: return false;
        }
    }
    // objects the dummy must never touch at all (no end of the line either)
    bool ignored(GameObject* o) {
        if (o->m_isTrigger) return true;                                  // touch triggers would fire
        switch (o->m_objectID) {
            case 142: case 1329:                                          // secret / user coins
            case 1275: case 1587: case 1588: case 1589: case 1598: case 1614:   // keys / collectibles
            case 1594:                                                    // toggle orb (switches groups on/off)
                return true;
            default: return false;
        }
    }

    void protect(float x0, float x1) {
        g_saved.clear();
        g_enders.clear();
        auto it = std::lower_bound(g_inter.begin(), g_inter.end(), x0,
                                   [](GameObject* o, float x) { return o->getPositionX() < x; });
        for (; it != g_inter.end() && (*it)->getPositionX() <= x1; ++it) {
            auto o = *it;
            Saved sv{o, typeinfo_cast<EnhancedGameObject*>(o), o->m_objectType, o->m_isActivated, o->m_isDisabled,
                     o->m_isDisabled2, false, false, false};
            if (sv.enh) {
                sv.enhActivated = sv.enh->m_activated;
                sv.byP1 = sv.enh->m_activatedByPlayer1;
                sv.byP2 = sv.enh->m_activatedByPlayer2;
            }
            g_saved.push_back(sv);
            if (o->m_objectType == GameObjectType::Breakable) {
                o->m_objectType = GameObjectType::Solid;                 // acts like a block, does not break
            } else if (endsPreview(o)) {
                o->m_objectType = GameObjectType::Decoration;            // never used, the line ends there
                g_enders.push_back(o);
            } else if (ignored(o)) {
                o->m_objectType = GameObjectType::Decoration;
            }
            // orbs, pads, speed / gravity / size portals stay as they are: the dummy uses them (no effects)
        }
    }
    void unprotect() {
        for (auto& s : g_saved) {
            s.obj->m_objectType = s.type;
            s.obj->m_isActivated = s.activated;
            s.obj->m_isDisabled = s.disabled;
            s.obj->m_isDisabled2 = s.disabled2;
            if (s.enh) {
                s.enh->m_activated = s.enhActivated;
                s.enh->m_activatedByPlayer1 = s.byP1;
                s.enh->m_activatedByPlayer2 = s.byP2;
            }
        }
        g_saved.clear();
    }

    bool hitsEnder() {
        if (g_enders.empty()) return false;
        auto r = g_fake->getObjectRect();
        for (auto o : g_enders) {
            if (r.intersectsRect(o->getObjectRect())) return true;
        }
        return false;
    }

    // the part of the level that is on screen (the line is only worked out where it can be seen)
    void viewRect(PlayLayer* pl, float& x0, float& x1, float& y0, float& y1) {
        auto win = CCDirector::get()->getWinSize();
        auto a = pl->m_objectLayer->convertToNodeSpace(CCPoint(0.f, 0.f));
        auto b = pl->m_objectLayer->convertToNodeSpace(CCPoint(win.width, win.height));
        x0 = std::min(a.x, b.x);
        x1 = std::max(a.x, b.x);
        y0 = std::min(a.y, b.y);
        y1 = std::max(a.y, b.y);
        if (!std::isfinite(x0) || !std::isfinite(x1) || x1 - x0 > 60000.f) {
            float px = pl->m_player1->getPositionX();
            x0 = px - 600.f;
            x1 = px + 1200.f;
            y0 = -1e9f;
            y1 = 1e9f;
        }
    }

    void run(PlayLayer* pl, PlayerObject* real, bool hold, int steps, float x0, float x1, float y0, float y1,
             std::vector<CCPoint>& pts) {
        pts.clear();
        g_fake->copyAttributes(real);
        copyPlayer(g_fake, real);              // exact physics copy of the real player
        g_fake->m_playEffects = false;         // no particles / sounds from the dummy
        g_fake->setVisible(false);

        g_sim = true;
        g_simDead = false;
        // g_sim must never stay on (the hitboxes stop being redrawn while it is on), whatever happens inside
        struct SimOff { ~SimOff() { g_sim = false; } } simOff;
        if (hold) g_fake->pushButton(PlayerButton::Jump);
        else g_fake->releaseButton(PlayerButton::Jump);
        pts.push_back(g_fake->getPosition());
        for (int i = 0; i < steps && !g_simDead; ++i) {
            g_fake->update(kTick);
            pl->checkCollisions(g_fake, kTick, false);
            takeSpeed(pl->m_player1, g_keep1);
            takeSpeed(pl->m_player2, g_keep2);
            auto p = g_fake->getPosition();
            pts.push_back(p);
            if (hitsEnder()) break;
            // off screen: the rest of the line could not be seen anyway
            if (p.x > x1 + 40.f || p.x < x0 - 40.f || p.y > y1 + 120.f || p.y < y0 - 120.f) break;
        }
    }

    void draw() {
        g_node->clear();
        // one segment per 2 ticks (half the drawing work, the line looks the same), the last point always
        auto line = [](std::vector<CCPoint> const& v, ccColor4F col) {
            if (v.size() < 2) return;
            size_t prev = 0;
            for (size_t i = 2; i < v.size(); i += 2) {
                g_node->drawSegment(v[prev], v[i], 0.9f, col);
                prev = i;
            }
            if (prev != v.size() - 1) g_node->drawSegment(v[prev], v.back(), 0.9f, col);
        };
        line(g_hold, {0.3f, 1.f, 0.5f, 0.9f});
        line(g_free, {1.f, 0.35f, 0.35f, 0.9f});
    }
}

bool simulating() { return g_sim; }
bool isDummy(PlayerObject* p) { return p && p == g_fake; }
PlayerObject* dummy() { return g_fake; }

// Only real obstacles end the preview.
void onSimDeath(GameObject* obj) {
    if (obj) {
        switch (obj->m_objectType) {
            case GameObjectType::Hazard:
            case GameObjectType::AnimatedHazard:
            case GameObjectType::Solid:
            case GameObjectType::Slope:
            case GameObjectType::Breakable: break;
            default: return;
        }
    }
    g_simDead = true;
}

void reset() {
    if (g_fake) {
        g_fake->release();
        g_fake = nullptr;
    }
    g_owner = nullptr;
    g_node = nullptr;          // belongs to the old level
    g_hideLayer = nullptr;     // (also the level's: it goes with it)
    g_inter.clear();
    g_count = 0;
    g_built = false;
    g_hold.clear();
    g_free.clear();
    g_sim = false;
    g_every = 2;
    g_costMs = 0.f;
}

void forget() {
    g_fake = nullptr;          // its level was destroyed without telling us: leaking one dummy beats a crash
    reset();
}

// ---- v2.0.3: the dummy plays ahead for Pathfinder v2 ----
// While Pathfinder v2 searches, the Pathfinder is on by itself: before the bot tries the switches right before a
// death for real (a level reset each, 50-90 ms in big levels), the dummy plays each of them - from the player's
// exact state at that tick, with the button held / let go from there on - in a few microseconds per tick. The bot
// then tries first the switch in the MIDDLE of those that get past the spot (see Bot.cpp, guideCands), and the
// green / red lines show the dummy from the switch it tries next. Everything the dummy touches is put back exactly
// like for the normal preview (see update); objects ahead of the dummy's start are used as new (the real try may
// have used an orb there already).
namespace {
    bool ensureDummy(PlayLayer* pl) {
        if (!pl || !pl->m_objectLayer) return false;
        if (g_owner != pl || !g_fake) {
            reset();
            g_owner = pl;
            g_hideLayer = CCLayer::create();
            g_hideLayer->setVisible(false);
            pl->m_objectLayer->addChild(g_hideLayer, -1000);
            g_fake = PlayerObject::create(1, 1, pl, g_hideLayer, false);
            if (!g_fake) return false;
            g_fake->retain();
            g_fake->setVisible(false);
        }
        return true;
    }
    // objects ahead of x: unused again (the real try may have used them after the state the dummy starts from)
    void freshFrom(float x) {
        for (auto& s : g_saved) {
            if (s.obj->getPositionX() < x) continue;
            s.obj->m_isActivated = false;
            if (s.enh) {
                s.enh->m_activated = false;
                s.enh->m_activatedByPlayer1 = false;
                s.enh->m_activatedByPlayer2 = false;
            }
        }
    }
    // the dummy as player 1 was in `st`, the button held / let go from now on (p2, v2.0.9: player 2 - 2-player
    // levels, dual parts)
    void startFrom(PlayLayer* pl, PState const& st, bool hold, bool p2 = false) {
        g_fake->copyAttributes((p2 && pl->m_player2) ? pl->m_player2 : pl->m_player1);
        loadPlayer(g_fake, st);
        g_fake->m_playEffects = false;
        g_fake->setVisible(false);
        if (hold) g_fake->pushButton(PlayerButton::Jump);
        else g_fake->releaseButton(PlayerButton::Jump);
    }
}

bool probe(PlayLayer* pl, std::vector<ProbeJob> const& jobs, float dt, int maxTicks, float goalX,
           std::vector<ProbeResult>& out, double budgetMs) {
    out.assign(jobs.size(), ProbeResult{});
    if (!pl || !pl->m_player1 || jobs.empty() || g_sim || !(dt > 0.f) || maxTicks <= 0) return false;
    if (!ensureDummy(pl)) return false;
    ensureCache(pl);
    float lo = 1e30f;
    for (auto const& j : jobs)
        if (j.st && j.st->valid) lo = std::min(lo, j.st->pos.x);
    if (lo > 1e29f) return false;
    auto t0 = std::chrono::steady_clock::now();
    // the same things are kept as for the preview (see update), put back after every job
    auto& gs = pl->m_gameState;
    auto lastPortal1 = gs.m_lastActivatedPortal1;
    auto lastPortal2 = gs.m_lastActivatedPortal2;
    auto activated = gs.m_activatedObjectIDs;
    auto eventCounts = gs.m_gameEventCounts;
    auto timeMod = gs.m_timeModRelated;
    auto timeMod2 = gs.m_timeModRelated2;
    auto col1 = pl->m_player1CollisionBlock;
    auto col2 = pl->m_player2CollisionBlock;
    savePlayer(pl->m_player1, g_keep1);
    savePlayer(pl->m_player2, g_keep2);
    auto putBack = [&]() {
        gs.m_lastActivatedPortal1 = lastPortal1;
        gs.m_lastActivatedPortal2 = lastPortal2;
        gs.m_activatedObjectIDs = activated;
        gs.m_gameEventCounts = eventCounts;
        gs.m_timeModRelated = timeMod;
        gs.m_timeModRelated2 = timeMod2;
        pl->m_player1CollisionBlock = col1;
        pl->m_player2CollisionBlock = col2;
        restorePlayer(pl->m_player1, g_keep1);
        restorePlayer(pl->m_player2, g_keep2);
    };
    // (at most 4 blocks per tick: the dummy never gets past goalX + the margin within maxTicks)
    float reach = std::max(goalX, lo) + 160.f;
    protect(lo - 150.f, std::min(reach, lo + static_cast<float>(maxTicks) * dt * 12.f + 150.f) + 150.f);
    bool any = false;
    for (size_t i = 0; i < jobs.size(); ++i) {
        auto const& j = jobs[i];
        if (!j.st || !j.st->valid) continue;
        double used = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (any && used > budgetMs) break;          // out of time: the rest stay unknown (ran = false)
        if (any) putBack();
        any = true;
        freshFrom(j.st->pos.x + 1.f);
        auto& r = out[i];
        g_sim = true;
        g_simDead = false;
        {
            struct SimOff { ~SimOff() { g_sim = false; } } simOff;
            startFrom(pl, *j.st, j.hold, j.p2);
            r.ran = true;
            r.x = j.st->pos.x;
            int n = 0;
            bool down = j.hold;
            while (n < maxTicks && !g_simDead) {
                // (v2.0.5 / v2.0.8) more switches after the first one: the way on from there
                if (n >= 0 && (n == j.flipAt || n == j.flip2 || n == j.flip3)) {
                    down = !down;
                    if (down) g_fake->pushButton(PlayerButton::Jump);
                    else g_fake->releaseButton(PlayerButton::Jump);
                }
                g_fake->update(dt);
                pl->checkCollisions(g_fake, dt, false);
                takeSpeed(pl->m_player1, g_keep1);
                takeSpeed(pl->m_player2, g_keep2);
                ++n;
                if (g_simDead) break;
                float px = g_fake->getPositionX();
                if (px > r.x) r.x = px;
                if (hitsEnder()) break;             // a portal that changes the whole level: unknown from here
                if (px >= goalX) {
                    r.passed = true;
                    break;
                }
            }
            r.ticks = n;
            r.dead = g_simDead;
            if (!r.dead && n >= maxTicks) r.passed = true;     // alive for the whole look-ahead
        }
    }
    unprotect();
    putBack();
    return any;
}

// ---- v2.0.9: the dummy's own search (Common.hpp, plan - Bot.cpp, deepPlan) ----
// A real try costs a level reset (50-100 ms in big levels); the dummy plays a tick in microseconds. So the dummy
// now searches by itself the way Pathfinder v2 does - a switch, play on until it dies, the switches right before
// that death (the latest first), and so on, depth-first - and the real try only plays the way it found, all of it
// at once. A switch can come on ANY tick, 1 tick after the one before at the earliest (spam: at 240 TPS up to
// 120 clicks per second, at 480 TPS 240). States it reached already are skipped (the way on from there is the
// same). Everything the dummy touches is put back exactly like for probe.
namespace {
    // states the planner reached already: tick, rounded position / y speed, mode, button
    struct PlanSeen {
        std::vector<uint64_t> slot;
        size_t used = 0;
        void init() {
            constexpr size_t kSize = size_t(1) << 16;
            if (slot.size() != kSize) slot.assign(kSize, 0);
            else std::fill(slot.begin(), slot.end(), 0);
            used = 0;
        }
        // true = new (remembered now)
        bool add(uint64_t k) {
            if (slot.empty()) return true;
            if (k == 0) k = 1;
            if (used * 10 >= slot.size() * 7) return true;          // (full: nothing is skipped any more)
            size_t mask = slot.size() - 1;
            for (size_t i = static_cast<size_t>(k) & mask;; i = (i + 1) & mask) {
                if (slot[i] == k) return false;
                if (slot[i] == 0) {
                    slot[i] = k;
                    ++used;
                    return true;
                }
            }
        }
    };
    PlanSeen g_planSeen;
    uint64_t pmix(uint64_t h, uint64_t v) {
        uint64_t x = h ^ (v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2));
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        return x ^ (x >> 31);
    }
    // rounded to 1/16 unit (a block is 30 units)
    uint64_t pq(double v) {
        return std::isfinite(v) ? static_cast<uint64_t>(std::llround(v * 16.0)) : 0x7ff0ULL;
    }
    uint64_t planKey(int tick, bool down) {
        auto p = g_fake->getPosition();
        uint64_t h = pmix(0x9a17ULL, static_cast<uint64_t>(static_cast<uint32_t>(tick)));
        h = pmix(h, pq(p.x));
        h = pmix(h, pq(p.y));
        h = pmix(h, pq(static_cast<double>(g_fake->m_yVelocity)));
        uint64_t f = 0;
        int bit = 0;
        auto add = [&](bool b) { f |= static_cast<uint64_t>(b ? 1 : 0) << bit++; };
        add(g_fake->m_isShip); add(g_fake->m_isBird); add(g_fake->m_isDart); add(g_fake->m_isSwing);
        add(g_fake->m_isBall); add(g_fake->m_isRobot); add(g_fake->m_isSpider); add(g_fake->m_isUpsideDown);
        add(g_fake->m_isOnGround); add(g_fake->m_vehicleSize < 0.99f); add(down);
        return pmix(h, f);
    }
    constexpr size_t kPlanCands = 18;          // switches tried after one death of the dummy at most
}

bool plan(PlayLayer* pl, std::vector<PlanRoot> const& roots, bool p2, float dt, float spotX, float goalX,
          int maxTicks, int maxFlips, int window, double budgetMs, PlanOut& out) {
    out = PlanOut{};
    if (!pl || !pl->m_player1 || roots.empty() || g_sim || !(dt > 0.f) || maxTicks <= 0) return false;
    if (p2 && !pl->m_player2) return false;
    if (!ensureDummy(pl)) return false;
    ensureCache(pl);
    float lo = 1e30f;
    for (auto const& r : roots)
        if (r.st && r.st->valid && r.tick >= 0) lo = std::min(lo, r.st->pos.x);
    if (lo > 1e29f) return false;
    auto t0 = std::chrono::steady_clock::now();
    auto elapsed = [&]() {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    };
    // the same things are kept as for probe, put back after every piece the dummy plays
    auto& gs = pl->m_gameState;
    auto lastPortal1 = gs.m_lastActivatedPortal1;
    auto lastPortal2 = gs.m_lastActivatedPortal2;
    auto activated = gs.m_activatedObjectIDs;
    auto eventCounts = gs.m_gameEventCounts;
    auto timeMod = gs.m_timeModRelated;
    auto timeMod2 = gs.m_timeModRelated2;
    auto col1 = pl->m_player1CollisionBlock;
    auto col2 = pl->m_player2CollisionBlock;
    savePlayer(pl->m_player1, g_keep1);
    savePlayer(pl->m_player2, g_keep2);
    auto putBack = [&]() {
        gs.m_lastActivatedPortal1 = lastPortal1;
        gs.m_lastActivatedPortal2 = lastPortal2;
        gs.m_activatedObjectIDs = activated;
        gs.m_gameEventCounts = eventCounts;
        gs.m_timeModRelated = timeMod;
        gs.m_timeModRelated2 = timeMod2;
        pl->m_player1CollisionBlock = col1;
        pl->m_player2CollisionBlock = col2;
        restorePlayer(pl->m_player1, g_keep1);
        restorePlayer(pl->m_player2, g_keep2);
    };
    float reach = std::max(goalX, lo) + 160.f;
    protect(lo - 150.f, std::min(reach, lo + static_cast<float>(maxTicks) * dt * 12.f + 150.f) + 150.f);

    // the dummy's states of the piece it plays right now (ring: tick % W) - the switches after it start there
    int W = std::max(8, window);
    static std::vector<PState> ring;
    static std::vector<int> ringT;
    if (ring.size() != static_cast<size_t>(W)) ring.resize(static_cast<size_t>(W));
    ringT.assign(static_cast<size_t>(W), INT_MIN);
    int coarse = std::max(2, static_cast<int>(std::lround(0.5 / dt)));    // ticks per 1/120 s
    g_planSeen.init();

    struct Frame {
        int t0 = 0;                    // its switch (the root: the switch the real search tries)
        bool down = false;             // the button from then on
        std::vector<int> ct;           // the switches to try after it: their ticks, the latest first
        std::vector<PState> cs;        // ... and the dummy's state at the start of each of those ticks
        size_t next = 0;
    };
    bool any = false;
    int nodes = 0;
    long long ticks = 0;
    // plays one piece: from `st` (the start of tick t), the button `down` from then on. 0 = it died (the switches
    // to try are in fr), 1 = it got there, 2 = nothing more here (a state reached before, a portal before the spot,
    // out of time)
    auto runPiece = [&](PState const& st, int t, bool down, int rootTick, Frame& fr, float& xOut) -> int {
        if (any) putBack();
        any = true;
        freshFrom(st.pos.x + 1.f);
        ++nodes;
        int result = 2, dieT = -1;
        float x = st.pos.x;
        g_sim = true;
        g_simDead = false;
        {
            struct SimOff { ~SimOff() { g_sim = false; } } simOff;
            startFrom(pl, st, down, p2);
            for (int n = 0;; ++n) {
                int tk = t + n;
                if (tk - rootTick >= maxTicks) {        // alive for the whole look-ahead
                    result = 1;
                    break;
                }
                if (n > 0) {
                    if (!g_planSeen.add(planKey(tk, down))) break;     // reached before: nothing new from here
                    size_t k = static_cast<size_t>(tk) % static_cast<size_t>(W);
                    savePlayer(g_fake, ring[k]);
                    ringT[k] = tk;
                }
                g_fake->update(dt);
                pl->checkCollisions(g_fake, dt, false);
                takeSpeed(pl->m_player1, g_keep1);
                takeSpeed(pl->m_player2, g_keep2);
                ++ticks;
                if (g_simDead) {
                    result = 0;
                    dieT = tk;
                    break;
                }
                float px = g_fake->getPositionX();
                if (px > x) x = px;
                if (hitsEnder()) {                      // a portal that changes the whole level
                    if (px > spotX + 30.f) result = 1;  // (past the spot: the real game goes on from there)
                    break;
                }
                if (px >= goalX) {
                    result = 1;
                    break;
                }
                if ((n & 63) == 63 && elapsed() > budgetMs) break;
            }
        }
        xOut = x;
        if (result != 0) return result;
        // the switches to try after this piece: the latest first - every tick right before the death (spam), then
        // every 2nd, then every 1/60 s (not before its own switch: 1 tick after it at the earliest)
        fr.t0 = t;
        fr.down = down;
        fr.next = 0;
        fr.ct.clear();
        fr.cs.clear();
        int loT = std::max(t + 1, dieT - W + 1);
        for (int c = dieT; c >= loT && fr.ct.size() < kPlanCands;) {
            size_t k = static_cast<size_t>(c) % static_cast<size_t>(W);
            if (ringT[k] == c) {
                fr.ct.push_back(c);
                fr.cs.push_back(ring[k]);
            }
            int dist = dieT - c;
            c -= dist < 4 ? 1 : dist < 12 ? 2 : coarse * 2;
        }
        return fr.ct.empty() ? 2 : 0;
    };

    float bestX = spotX + 30.f;          // a way that does not get there must at least get a block past the spot
    int bestRoot = -1;
    std::vector<int> bestFlips;
    bool done = false;
    std::vector<Frame> stack;
    stack.reserve(static_cast<size_t>(std::max(1, maxFlips)) + 2);
    for (size_t ri = 0; ri < roots.size() && !done; ++ri) {
        auto const& R = roots[ri];
        if (!R.st || !R.st->valid || R.tick < 0) continue;
        double now = elapsed();
        if (now > budgetMs) break;
        // the first root may take a bigger part of the time (it is the one the search would try first)
        double rootEnd = std::min(budgetMs, now + budgetMs * (ri == 0 ? 0.4 : 0.2));
        stack.clear();
        Frame root;
        float x = 0.f;
        int r = runPiece(*R.st, R.tick, R.hold, R.tick, root, x);
        if (r == 1) {
            out.reached = true;
            out.root = static_cast<int>(ri);
            out.x = x;
            done = true;
            break;
        }
        if (x > bestX) {
            bestX = x;
            bestRoot = static_cast<int>(ri);
            bestFlips.clear();
        }
        if (r != 0) continue;
        stack.push_back(std::move(root));
        while (!stack.empty() && !done) {
            if (elapsed() > rootEnd) break;
            Frame& top = stack.back();
            if (top.next >= top.ct.size() || static_cast<int>(stack.size()) - 1 >= maxFlips) {
                stack.pop_back();
                continue;
            }
            int c = top.ct[top.next];
            PState st = std::move(top.cs[top.next]);
            ++top.next;
            bool down = !top.down;
            Frame child;
            float cx = 0.f;
            int cr = runPiece(st, c, down, R.tick, child, cx);
            // (`top` is not used after this point: the stack may grow)
            if (cr == 1 || cx > bestX) {
                std::vector<int> fl;
                fl.reserve(stack.size() + 1);
                for (size_t i = 1; i < stack.size(); ++i) fl.push_back(stack[i].t0);
                fl.push_back(c);
                if (cr == 1) {
                    out.reached = true;
                    out.root = static_cast<int>(ri);
                    out.flips = std::move(fl);
                    out.x = cx;
                    done = true;
                    break;
                }
                bestX = cx;
                bestRoot = static_cast<int>(ri);
                bestFlips = std::move(fl);
            }
            if (cr == 0) stack.push_back(std::move(child));
        }
    }
    if (!out.reached && bestRoot >= 0) {
        out.root = bestRoot;
        out.flips = std::move(bestFlips);
        out.x = bestX;
    }
    out.nodes = nodes;
    out.ticks = ticks;
    stack.clear();
    unprotect();
    putBack();
    return any;
}

void previewFrom(PlayLayer* pl, PState const& st, float dt) {
    if (!pl || !pl->m_player1 || !st.valid || g_sim || !(dt > 0.f)) return;
    if (!ensureDummy(pl)) return;
    if (!g_node) {
        g_node = kt::newDrawNode();
        pl->m_objectLayer->addChild(g_node, 9998);
    }
    if (!g_node->isVisible()) g_node->setVisible(true);
    ensureCache(pl);
    // as long as the normal preview (its length is in 60 fps frames: 4 ticks of 240 TPS each)
    int steps = static_cast<int>(std::max(10, Cfg::get().pathLen) * 4 * (0.25f / dt));
    steps = std::clamp(steps, 40, 6000);
    auto& gs = pl->m_gameState;
    auto lastPortal1 = gs.m_lastActivatedPortal1;
    auto lastPortal2 = gs.m_lastActivatedPortal2;
    auto activated = gs.m_activatedObjectIDs;
    auto eventCounts = gs.m_gameEventCounts;
    auto timeMod = gs.m_timeModRelated;
    auto timeMod2 = gs.m_timeModRelated2;
    auto col1 = pl->m_player1CollisionBlock;
    auto col2 = pl->m_player2CollisionBlock;
    savePlayer(pl->m_player1, g_keep1);
    savePlayer(pl->m_player2, g_keep2);
    auto putBack = [&]() {
        gs.m_lastActivatedPortal1 = lastPortal1;
        gs.m_lastActivatedPortal2 = lastPortal2;
        gs.m_activatedObjectIDs = activated;
        gs.m_gameEventCounts = eventCounts;
        gs.m_timeModRelated = timeMod;
        gs.m_timeModRelated2 = timeMod2;
        pl->m_player1CollisionBlock = col1;
        pl->m_player2CollisionBlock = col2;
        restorePlayer(pl->m_player1, g_keep1);
        restorePlayer(pl->m_player2, g_keep2);
    };
    float x = st.pos.x;
    protect(x - 150.f, x + static_cast<float>(steps) * dt * 12.f + 150.f);
    for (int k = 0; k < 2; ++k) {
        bool hold = k == 0;
        auto& pts = hold ? g_hold : g_free;
        pts.clear();
        if (k == 1) putBack();
        freshFrom(x + 1.f);
        g_sim = true;
        g_simDead = false;
        struct SimOff { ~SimOff() { g_sim = false; } } simOff;
        startFrom(pl, st, hold);
        pts.push_back(g_fake->getPosition());
        for (int i = 0; i < steps && !g_simDead; ++i) {
            g_fake->update(dt);
            pl->checkCollisions(g_fake, dt, false);
            takeSpeed(pl->m_player1, g_keep1);
            takeSpeed(pl->m_player2, g_keep2);
            pts.push_back(g_fake->getPosition());
            if (hitsEnder()) break;
        }
    }
    unprotect();
    putBack();
    draw();
}

void update(PlayLayer* pl) {
    auto& c = Cfg::get();
    bool on = c.pathfinder && pl->m_player1 && !pl->m_player1->m_isDead && !pl->m_isPaused && !counter::isCounting() &&
              !bot::searching();
    if (!on) {
        if (g_node && g_node->isVisible()) g_node->setVisible(false);
        return;
    }

    if (g_owner != pl || !g_fake) {
        reset();
        g_owner = pl;
        g_hideLayer = CCLayer::create();
        g_hideLayer->setVisible(false);
        pl->m_objectLayer->addChild(g_hideLayer, -1000);
        g_fake = PlayerObject::create(1, 1, pl, g_hideLayer, false);
        if (!g_fake) return;
        g_fake->retain();
        g_fake->setVisible(false);
    }
    if (!g_node) {
        g_node = kt::newDrawNode();
        pl->m_objectLayer->addChild(g_node, 9998);
    }
    bool wasHidden = !g_node->isVisible();
    if (wasHidden) g_node->setVisible(true);

    // every second frame is enough for a smooth line (the line just switched on: worked out at once). When
    // working it out takes long on this device / level (many objects), only every third or fourth frame - the
    // game stays smooth instead of the line being fresh every frame.
    ++g_frame;
    bool now = wasHidden || g_hold.empty() || (g_frame % static_cast<unsigned>(g_every)) == 0;
    if (!now) return;
    auto t0 = std::chrono::steady_clock::now();
    struct Timer {
        std::chrono::steady_clock::time_point t0;
        ~Timer() {
            float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
            g_costMs = g_costMs * 0.8f + ms * 0.2f;
            g_every = g_costMs > 6.f ? 4 : g_costMs > 3.f ? 3 : 2;
        }
    } timer{t0};

    ensureCache(pl);
    int steps = std::max(10, c.pathLen) * 4;   // length is in 60 fps frames -> 4 ticks each
    float x0, x1, y0, y1;
    viewRect(pl, x0, x1, y0, y1);
    float px = pl->m_player1->getPositionX();
    // Everything the dummy could change outside of itself is saved and put back afterwards: your players, the
    // level's last portals, its list of used orbs / pads / portals, its event counts, its speed state and which
    // collision blocks the players touch.
    auto& gs = pl->m_gameState;
    auto lastPortal1 = gs.m_lastActivatedPortal1;
    auto lastPortal2 = gs.m_lastActivatedPortal2;
    auto activated = gs.m_activatedObjectIDs;
    auto eventCounts = gs.m_gameEventCounts;
    auto timeMod = gs.m_timeModRelated;
    auto timeMod2 = gs.m_timeModRelated2;
    auto col1 = pl->m_player1CollisionBlock;
    auto col2 = pl->m_player2CollisionBlock;
    savePlayer(pl->m_player1, g_keep1);
    savePlayer(pl->m_player2, g_keep2);
    protect(std::min(px, x0) - 150.f, std::min(px + steps * kTick * 12.f, x1 + 40.f) + 150.f);
    run(pl, pl->m_player1, true, steps, x0, x1, y0, y1, g_hold);
    run(pl, pl->m_player1, false, steps, x0, x1, y0, y1, g_free);
    unprotect();
    gs.m_lastActivatedPortal1 = lastPortal1;
    gs.m_lastActivatedPortal2 = lastPortal2;
    gs.m_activatedObjectIDs = std::move(activated);
    gs.m_gameEventCounts = std::move(eventCounts);
    gs.m_timeModRelated = timeMod;
    gs.m_timeModRelated2 = timeMod2;
    pl->m_player1CollisionBlock = col1;
    pl->m_player2CollisionBlock = col2;
    restorePlayer(pl->m_player1, g_keep1);
    restorePlayer(pl->m_player2, g_keep2);
    draw();
}

} // namespace kt::path
