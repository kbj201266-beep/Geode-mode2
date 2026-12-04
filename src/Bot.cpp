// Pathfinder v2: a bot that plays the level by itself until it finds a way to the end. (The old Pathfinder - the
// green / red preview lines - stays as it is, see Path.cpp.)
//
// How it searches - the same idea as the window counter, "press as early and let go as late as you can":
//  - A way is a list of switches of player 1's button: press at tick a, let go at tick b, press at c ...
//  - It lets the level run without pressing. Where that dies, a press is needed somewhere before: it tries the
//    EARLIEST press first (the tick right after), then one tick later, and so on.
//  - After a press it keeps holding. Where that dies, it has to let go somewhere before: it tries the LATEST
//    release first (the tick of the death), then one tick earlier, and so on.
//  - When every try after a switch loses, that switch was wrong: it goes back to the switch before it and tries
//    that one's next tick (a depth-first search).
//  - Every try is played by the real game - every block, slope, orb, pad, portal, trigger and moving object like
//    in a normal attempt - from a practice checkpoint the bot saved on the way there, so a try never starts the
//    level over. The first ticks after every checkpoint load are compared with the recorded run; a checkpoint
//    that does not repeat the run exactly is thrown away (the try is done again from an earlier one).
//  - It remembers every state that is known to lose (tick, button held or not, position, speed, y speed, game
//    mode, gravity, size ...) and ends a try the moment it reaches one of them - most tries end after a few
//    ticks that way, the search does not explode.
//  - It runs at your TPS (Physical TPS): at another TPS the physics are a bit different, so it finds another way.
//  - A try that reaches the end of the level wins: the way is saved as a new replay "<level> bot" (its clicks
//    and its whole path, one point per tick) and the replay bot (Playback) plays it right away, exactly along
//    the found path. It can be counted like any replay.
// Not for platformer levels and 2-player levels (the bot has one button).
#include "Common.hpp"
#include "PlayerState.hpp"
#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_set>

using namespace geode::prelude;

namespace kt::bot {

namespace {
    constexpr size_t kMaxCps = 600;           // checkpoints kept at most (older ones are thinned out)
    constexpr size_t kMaxMemo = 4000000;      // losing states remembered at most (then forgotten, never wrong)
    constexpr int kValidate = 6;              // ticks after a checkpoint load compared with the recorded run

    struct Snap { float x = 0.f, y = 0.f, rot = 0.f; double yv = 0.0; bool ok = false; };
    // one tick of a segment's own run: its state (for the memory of losing states) and where the players were
    struct TickRec { uint64_t sig = 0; Snap p[2]; };

    struct Cp {
        int tick = 0;
        CheckpointObject* obj = nullptr;      // retained
        PState p1, p2;                        // everything of the players the game's checkpoint forgets
        int owner = 0;                        // index of the path segment whose run took it
        bool held = false;                    // taken while the button was held
        bool checked = false;                 // a load from it repeated the recorded run
    };

    // One piece of the way: from the tick of its switch on, the button is held (or not)
    struct Seg {
        int start = 0;                        // tick of the switch (the input happens at the start of this tick)
        bool held = false;
        int end = -1;                         // tick its own run died (or was known to lose), -1 = not run yet
        int next = 0;                         // next tick to try for the switch after it
        std::vector<TickRec> rec;             // ticks start .. end of its own run
    };

    struct State {
        bool on = false;
        PlayLayer* owner = nullptr;
        std::vector<Seg> path;
        std::vector<Cp> cps;
        std::unordered_set<uint64_t> dead;    // states known to lose
        // the try running now
        bool needLoad = false, expectReset = false;
        bool runDead = false, runDone = false;
        int runEnd = 0;
        int loadCp = -1, loadTick = 0;        // checkpoint it started from (-1 = the level start)
        int shift = 0;                        // our tick = the game's tick counter + shift
        bool alignNext = false;               // the first step after a checkpoint load is the checkpoint's tick
        int nextTick = 0, tick = 0, segIdx = 0;
        bool held = false, injecting = false;
        int validateLeft = 0;
        int nextCpTick = INT_MAX;
        float stallX = -1e9f;
        int stallTick = 0;
        float runX = 0.f;
        // this search
        int tps = 240, cpEvery = 60;
        bool heldCps = true, validateOn = true;
        int runs = 0, badCps = 0, goodCps = 0, badHeld = 0, lost = 0;
        float bestX = 0.f;
        std::chrono::steady_clock::time_point t0;
        std::string msg = "Idle";
        // after Stop: the level restarts (not one of your attempts)
        bool restartAfter = false, ownReset = false;
        // drawing
        CCDrawNode* node = nullptr;
        int serial = 0, drawn = -1;
        unsigned drawTick = 0;
    } g;

    // ---------- state fingerprint ----------
    uint64_t smix(uint64_t x) {
        x += 0x9e3779b97f4a7c15ULL;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        return x ^ (x >> 31);
    }
    uint64_t mix(uint64_t h, uint64_t v) { return smix(h ^ smix(v)); }
    uint64_t bitsF(float v) { uint32_t b = 0; std::memcpy(&b, &v, sizeof b); return b; }
    uint64_t bitsD(double v) { uint64_t b = 0; std::memcpy(&b, &v, sizeof b); return b; }

    uint64_t playerSig(PlayerObject* p, uint64_t h) {
        unsigned f = 0;
        int bit = 0;
        auto add = [&](bool b) { f |= (b ? 1u : 0u) << bit++; };
        add(p->m_isShip); add(p->m_isBird); add(p->m_isBall); add(p->m_isDart); add(p->m_isRobot);
        add(p->m_isSpider); add(p->m_isSwing); add(p->m_isUpsideDown); add(p->m_isOnGround); add(p->m_isDashing);
        add(p->m_isSideways); add(p->m_isGoingLeft); add(p->m_isOnSlope); add(p->m_jumpBuffered);
        auto pos = p->getPosition();
        h = mix(h, bitsF(pos.x));
        h = mix(h, bitsF(pos.y));
        h = mix(h, bitsD(static_cast<double>(p->m_yVelocity)));
        h = mix(h, f);
        h = mix(h, bitsF(static_cast<float>(p->m_vehicleSize)));
        h = mix(h, bitsF(static_cast<float>(p->m_playerSpeed)));
        return h;
    }
    uint64_t stateSig(PlayLayer* pl, bool dual) {
        uint64_t h = playerSig(pl->m_player1, 0x51u);
        if (dual && pl->m_player2) h = playerSig(pl->m_player2, mix(h, 0x52u));
        return h;
    }
    // "this state at tick t, the button was `prev` before the tick and is `want` from now on" - a fresh press
    // (an orb, a cube jump) is not the same as a button that was already held, so both are part of the key
    uint64_t key(int t, bool prev, bool want, uint64_t sig) {
        return mix(mix(sig, static_cast<uint32_t>(t)), 0xB0B0u + (prev ? 2u : 0u) + (want ? 1u : 0u));
    }

    void takeSnap(PlayerObject* p, Snap& o) {
        o.ok = p != nullptr;
        if (!p) return;
        auto pos = p->getPosition();
        o.x = pos.x;
        o.y = pos.y;
        o.rot = p->getRotation();
        o.yv = p->m_yVelocity;
    }

    // ---------- checkpoints ----------
    void freeCp(Cp& c) {
        if (c.obj) c.obj->release();
        c.obj = nullptr;
    }
    void releaseCps() {
        for (auto& c : g.cps) freeCp(c);
        g.cps.clear();
    }
    // segment `from` and everything after it left the way: their checkpoints are of no use any more
    void dropCpsFrom(int from) {
        std::vector<Cp> keep;
        keep.reserve(g.cps.size());
        for (auto& c : g.cps) {
            if (c.owner >= from) freeCp(c);
            else keep.push_back(std::move(c));
        }
        g.cps = std::move(keep);
    }
    // too many checkpoints: every second one of the older two thirds goes (a try from there just runs longer)
    void thinCps() {
        std::vector<Cp> keep;
        keep.reserve(g.cps.size());
        size_t n = g.cps.size(), old = n * 2 / 3;
        for (size_t i = 0; i < n; ++i) {
            if (i < old && (i % 2) == 1) freeCp(g.cps[i]);
            else keep.push_back(std::move(g.cps[i]));
        }
        g.cps = std::move(keep);
    }
    // The latest checkpoint on the way to the newest segment: taken by an earlier segment, before the way
    // switched away from that segment.
    int pickCp() {
        int d = static_cast<int>(g.path.size()) - 1;
        int best = -1, bestTick = -1;
        for (int i = 0; i < static_cast<int>(g.cps.size()); ++i) {
            auto const& c = g.cps[i];
            if (!c.obj || c.owner < 0 || c.owner > d - 1) continue;
            if (c.held && !g.heldCps) continue;
            if (c.tick > g.path[c.owner + 1].start) continue;
            if (c.tick > bestTick) {
                bestTick = c.tick;
                best = i;
            }
        }
        return best;
    }
    void takeCp(PlayLayer* pl, int f, int owner, bool dual) {
        auto cp = pl->createCheckpoint();
        if (!cp) return;
        cp->retain();
        Cp c;
        c.tick = f;
        c.obj = cp;
        c.owner = owner;
        c.held = g.held;
        savePlayer(pl->m_player1, c.p1);
        savePlayer(dual ? pl->m_player2 : nullptr, c.p2);
        g.cps.push_back(std::move(c));
    }

    // ---------- search ----------
    void clearSearch() {
        releaseCps();
        g.path.clear();
        std::unordered_set<uint64_t>().swap(g.dead);
        g.on = false;
        g.needLoad = g.runDead = g.runDone = g.expectReset = g.injecting = g.alignNext = false;
        g.held = false;
        ++g.serial;
        if (g.node) g.node->clear();
    }

    // a held button is let go before the bot stops (it never stays pressed)
    void releaseHeld() {
        if (!g.held) return;
        g.held = false;
        auto pl = PlayLayer::get();
        if (!pl || pl != g.owner) return;
        g.injecting = true;
        pl->handleButton(false, 1, true);
        g.injecting = false;
    }

    void stopSearch(std::string const& why, bool restart) {
        bool was = g.on;
        releaseHeld();
        clearSearch();
        g.msg = why;
        g.restartAfter = restart && was && g.owner && PlayLayer::get() == g.owner;
        log::info("[bot] {}", why);
        if (was) Notification::create(why.c_str(), NotificationIcon::Info, 3.f)->show();
    }

    // the next try: the newest segment's run, from the latest checkpoint on its way
    void startRun(PlayLayer* pl) {
        g.needLoad = false;
        // checkpoints of an earlier, unfinished run of this same segment (the level was reset under it): its
        // new run takes them again
        dropCpsFrom(static_cast<int>(g.path.size()) - 1);
        if (g.cps.size() > kMaxCps) thinCps();
        auto& top = g.path.back();
        top.rec.clear();
        top.end = -1;
        g.runDead = g.runDone = false;
        g.runEnd = 0;
        g.loadCp = pickCp();
        g.loadTick = g.loadCp >= 0 ? g.cps[g.loadCp].tick : 0;
        g.held = g.loadCp >= 0 && g.cps[g.loadCp].held;
        g.segIdx = 0;
        while (g.segIdx + 1 < static_cast<int>(g.path.size()) && g.path[g.segIdx + 1].start <= g.loadTick) ++g.segIdx;
        g.validateLeft = (g.validateOn && g.loadCp >= 0 && !g.cps[g.loadCp].checked) ? kValidate : 0;
        g.nextCpTick = top.held ? top.start : top.start + 1;
        g.stallX = -1e9f;
        g.stallTick = g.loadTick;
        g.runX = 0.f;
        ++g.runs;
        g.expectReset = true;
        if (g.loadCp < 0) {
            pl->resetLevelFromStart();
        } else {
            // a practice respawn at OUR checkpoint (like the window counter): the whole level is reset - orbs,
            // triggers, moving objects - and then the checkpoint is loaded
            auto arr = CCArray::create();
            arr->addObject(g.cps[g.loadCp].obj);
            auto oldArr = pl->m_checkpointArray;
            bool oldPractice = pl->m_isPracticeMode;
            pl->m_checkpointArray = arr;
            pl->m_isPracticeMode = true;
            pl->resetLevel();
            pl->m_checkpointArray = oldArr;
            pl->m_isPracticeMode = oldPractice;
        }
        g.expectReset = false;
    }

    // the checkpoint of this try did not repeat the recorded run: it is thrown away, the try runs again from an
    // earlier one. Checkpoints taken while holding are not used any more if they fail a few times.
    void badCheckpoint() {
        ++g.badCps;
        if (g.loadCp >= 0 && g.loadCp < static_cast<int>(g.cps.size())) {
            if (g.cps[g.loadCp].held && ++g.badHeld >= 3 && g.heldCps) {
                g.heldCps = false;
                log::info("[bot] checkpoints taken while holding do not repeat the run here - not used any more");
            }
            freeCp(g.cps[g.loadCp]);
            g.cps.erase(g.cps.begin() + g.loadCp);
        }
        g.loadCp = -1;
        // nothing repeats exactly (a random trigger, another mod...): stop comparing, take the runs as they are
        if (g.validateOn && g.badCps >= 30 && g.goodCps * 4 < g.badCps) {
            g.validateOn = false;
            log::info("[bot] checkpoints rarely repeat the run exactly ({} of {}) - no more comparing", g.goodCps,
                      g.goodCps + g.badCps);
        }
        g.runDead = g.runDone = false;
        g.needLoad = true;
    }

    // every way on from the newest segment loses: all of its states are remembered as losing, it is dropped
    void failTop() {
        int d = static_cast<int>(g.path.size()) - 1;
        auto& top = g.path[d];
        if (top.end >= top.start) {
            if (g.dead.size() > kMaxMemo) {
                std::unordered_set<uint64_t>().swap(g.dead);
                log::info("[bot] memory of losing states was full - started over");
            }
            for (int t = top.start; t <= top.end; ++t) {
                size_t i = static_cast<size_t>(t - top.start);
                // its first tick is the switch itself (the level start has none)
                bool prev = (t == top.start && d > 0) ? !top.held : top.held;
                if (i < top.rec.size()) g.dead.insert(key(t, prev, top.held, top.rec[i].sig));
            }
        }
        dropCpsFrom(d);
        g.path.pop_back();
        ++g.serial;
    }

    // the next switch to try: press = earliest first, release = latest first; nothing left = go back
    void pickNext() {
        while (!g.path.empty()) {
            int d = static_cast<int>(g.path.size()) - 1;
            Seg& top = g.path[d];
            int lo = top.start + 1, hi = top.end;
            while (true) {
                int c;
                if (!top.held) {
                    if (top.next > hi) break;
                    c = top.next++;
                } else {
                    if (top.next < lo) break;
                    c = top.next--;
                }
                if (c < lo || c > hi) continue;
                size_t i = static_cast<size_t>(c - top.start);
                if (i >= top.rec.size()) continue;
                if (g.dead.count(key(c, top.held, !top.held, top.rec[i].sig))) continue;     // known to lose
                Seg child;
                child.start = c;
                child.held = !top.held;
                g.path.push_back(std::move(child));
                g.needLoad = true;
                ++g.serial;
                return;
            }
            failTop();
        }
        stopSearch("Pathfinder v2: no way found - every try loses (one button is not enough, or try another TPS)",
                   true);
    }

    void runEnded() {
        g.runDead = false;
        int d = static_cast<int>(g.path.size()) - 1;
        auto& top = g.path[d];
        int e = g.runEnd;
        if (e < top.start) {
            // died on the way to its own switch: the way there did not repeat (checkpoint drift)
            if (g.loadCp >= 0) {
                badCheckpoint();
                return;
            }
            // even from the level start: this switch cannot be tried - it counts as lost
            ++g.lost;
            dropCpsFrom(d);
            g.path.pop_back();
            ++g.serial;
            pickNext();
            return;
        }
        top.end = e;
        if (top.rec.size() > static_cast<size_t>(e - top.start + 1)) top.rec.resize(static_cast<size_t>(e - top.start + 1));
        top.next = top.held ? e : top.start + 1;
        ++g.serial;
        pickNext();
    }

    void found(PlayLayer* pl) {
        g.runDone = false;
        int d = static_cast<int>(g.path.size()) - 1;
        int endTick = std::max(g.tick, g.path[d].start);
        std::vector<counter::Input> inputs;
        int presses = 0;
        for (int i = 1; i <= d; ++i) {
            counter::Input in;
            in.frame = g.path[i].start;
            in.down = g.path[i].held;
            in.p1 = true;
            inputs.push_back(in);
            if (in.down) ++presses;
        }
        if (g.path[d].held) {             // let go at the end
            counter::Input in;
            in.frame = endTick + 1;
            in.down = false;
            in.p1 = true;
            inputs.push_back(in);
        }
        // the path: each tick from the segment that covers it on the found way
        std::vector<counter::BotTick> track(static_cast<size_t>(endTick) + 1);
        for (int i = 0; i <= d; ++i) {
            auto const& sg = g.path[i];
            int to = i < d ? g.path[i + 1].start - 1 : endTick;
            for (int t = std::max(0, sg.start); t <= to && t <= endTick; ++t) {
                size_t k = static_cast<size_t>(t - sg.start);
                if (k >= sg.rec.size()) break;
                auto& dst = track[static_cast<size_t>(t)];
                for (int j = 0; j < 2; ++j) {
                    auto const& sn = sg.rec[k].p[j];
                    dst.ok[j] = sn.ok;
                    dst.x[j] = sn.x;
                    dst.y[j] = sn.y;
                    dst.rot[j] = sn.rot;
                    dst.yv[j] = sn.yv;
                }
            }
        }
        int runs = g.runs, tps = g.tps;
        float secs = std::chrono::duration<float>(std::chrono::steady_clock::now() - g.t0).count();
        releaseHeld();
        clearSearch();                     // the checkpoints go before the level restarts
        std::string res = counter::adoptBotReplay(inputs, track, tps);
        g.msg = fmt::format("Found a way: {} presses, {} tries, {:.0f}s - {}", presses, runs, secs, res);
        log::info("[bot] found a way at {} TPS: {} presses, {} tries, {:.1f}s, {} bad checkpoints, {} lost - {}", tps,
                  presses, runs, secs, g.badCps, g.lost, res);
        Notification::create(g.msg.c_str(), NotificationIcon::Success, 4.f)->show();
        FMODAudioEngine::sharedEngine()->playEffect(std::string("ding_9.wav"_spr), 1.f, 1.f, 1.f);
        (void)pl;
    }

    float pctOf(float x) {
        float len = g.owner ? g.owner->m_levelLength : 0.f;
        return len > 1.f ? std::clamp(x / len * 100.f, 0.f, 100.f) : 0.f;
    }
}

// ================= API =================

bool searching() { return g.on; }
bool busy() { return g.on && (g.needLoad || g.runDead || g.runDone); }
bool injecting() { return g.injecting; }
bool holdAttempts() { return g.on || g.ownReset; }
bool restartPending() { return g.restartAfter; }

std::string start() {
    auto pl = PlayLayer::get();
    if (!pl) return "Open this inside a level";
    if (g.on) return "Already searching";
    if (counter::isCounting()) return "The window counter is counting - stop it first";
    if (pl->m_isPlatformer) return "Platformer levels are not supported";
    if (pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode)
        return "2-player levels are not supported (the bot has one button)";
    if (!pl->m_player1) return "The level is not ready";
    counter::setMode(counter::Mode::Disabled);     // no recording / replay bot while it searches
    clearSearch();
    g.owner = pl;
    g.on = true;
    g.path.push_back(Seg{});
    double t = Cfg::get().currentTps();
    g.tps = std::isfinite(t) ? static_cast<int>(std::lround(std::clamp(t, 240.0, 1e9))) : 240;
    // a checkpoint every 1/4 s of level time while the button is up
    g.cpEvery = std::max(30, g.tps / 4);
    g.heldCps = true;
    g.validateOn = true;
    g.runs = g.badCps = g.goodCps = g.badHeld = g.lost = 0;
    g.bestX = 0.f;
    g.restartAfter = false;
    g.needLoad = true;
    g.t0 = std::chrono::steady_clock::now();
    g.msg = "Searching";
    ++g.serial;
    log::info("[bot] search started at {} TPS", g.tps);
    return "Pathfinder v2 searching at " + std::to_string(g.tps) + " TPS - close the menu and resume";
}

std::string stop() {
    if (!g.on) return "Pathfinder v2 is not running";
    stopSearch("Pathfinder v2 stopped", true);
    return "Stopped";
}

void onReset(PlayLayer* pl) {
    if (!g.on || pl != g.owner) return;
    if (!g.expectReset) {            // someone else reset the level: this try runs again
        g.needLoad = true;
        return;
    }
    if (g.loadCp >= 0 && g.loadCp < static_cast<int>(g.cps.size())) {
        auto const& c = g.cps[g.loadCp];
        loadPlayer(pl->m_player1, c.p1);
        loadPlayer(pl->m_player2, c.p2);
        // The checkpoint holds the state from the start of its tick, so the first step after the load IS that
        // tick - whatever the game's tick counter says after the respawn (it can be one off). Lined up there.
        g.shift = g.loadTick - counter::tickOf(pl);
        g.alignNext = true;
    } else {
        // from the level start the ticks are the game's own, exactly like recording and playback count them
        g.shift = 0;
        g.alignNext = false;
    }
    pl->m_queuedButtons.clear();     // nothing left over from the last try
    g.nextTick = g.loadTick;
    g.tick = g.loadTick;
}

void beforeStep(GJBaseGameLayer* l) {
    if (!g.on || g.needLoad || g.runDead || g.runDone || g.path.empty()) return;
    auto pl = PlayLayer::get();
    if (!pl || pl != g.owner || static_cast<GJBaseGameLayer*>(pl) != l || !pl->m_player1) return;
    if (g.alignNext) {
        g.alignNext = false;
        g.shift = g.loadTick - counter::tickOf(l);
    }
    int f = counter::tickOf(l) + g.shift;
    if (f < g.nextTick) return;                  // the same tick (a second step call inside it)
    g.nextTick = f + 1;
    g.tick = f;
    bool dual = pl->m_gameState.m_isDualMode && pl->m_player2;
    while (g.segIdx + 1 < static_cast<int>(g.path.size()) && g.path[g.segIdx + 1].start <= f) ++g.segIdx;
    int d = static_cast<int>(g.path.size()) - 1;
    auto& top = g.path[d];
    bool want = g.path[g.segIdx].held;

    if (f < top.start) {
        // on the way to the switch being tried: the first ticks after the checkpoint must be the recorded ones
        if (g.validateLeft > 0) {
            auto const& seg = g.path[g.segIdx];
            int i = f - seg.start;
            if (i >= 0 && i < static_cast<int>(seg.rec.size())) {
                if (seg.rec[static_cast<size_t>(i)].sig != stateSig(pl, dual)) {
                    badCheckpoint();
                    return;
                }
            }
            if (--g.validateLeft == 0 && g.loadCp >= 0 && g.loadCp < static_cast<int>(g.cps.size())) {
                g.cps[g.loadCp].checked = true;
                ++g.goodCps;
            }
        }
    } else {
        // the newest segment's own ticks (its only run): recorded
        TickRec r;
        r.sig = stateSig(pl, dual);
        takeSnap(pl->m_player1, r.p[0]);
        if (dual) takeSnap(pl->m_player2, r.p[1]);
        size_t i = static_cast<size_t>(f - top.start);
        while (top.rec.size() < i) top.rec.push_back(top.rec.empty() ? r : top.rec.back());   // (skipped ticks)
        if (top.rec.size() == i) top.rec.push_back(r);
        else top.rec[i] = r;
        // known to lose from here with this button: the try is over
        if (f > top.start && g.dead.count(key(f, want, want, r.sig))) {
            g.runDead = true;
            g.runEnd = f;
            return;
        }
        float x = pl->m_player1->getPositionX();
        if (x > g.runX) g.runX = x;
        if (x > g.bestX) g.bestX = x;
        // no movement for 10 s of level time (stuck somewhere): counts as lost (either way counts as movement:
        // reverse portals send the player left)
        if (std::fabs(x - g.stallX) > 30.f) {
            g.stallX = x;
            g.stallTick = f;
        } else if (f - g.stallTick > g.tps * 10) {
            g.runDead = true;
            g.runEnd = f;
            return;
        }
        // checkpoints along its run (before the input of this tick)
        if (f >= g.nextCpTick) {
            g.nextCpTick = f + g.cpEvery;
            if (!g.held || g.heldCps) takeCp(pl, f, d, dual);
        }
    }
    if (want != g.held) {
        g.held = want;
        g.injecting = true;
        l->handleButton(want, 1, true);
        g.injecting = false;
    }
}

bool onDeath(PlayLayer* pl, GameObject*) {
    if (!g.on || pl != g.owner) return false;
    if (!g.needLoad && !g.runDead && !g.runDone) {
        g.runDead = true;
        g.runEnd = g.tick;
    }
    return true;
}

bool onEnd() {
    if (!g.on) return false;
    if (!g.needLoad && !g.runDead) g.runDone = true;
    return true;
}

void update(PlayLayer* pl) {
    if (!g.on) {
        if (g.restartAfter) {
            g.restartAfter = false;
            if (pl && pl == g.owner) {
                g.ownReset = true;
                pl->resetLevelFromStart();
                g.ownReset = false;
            }
        }
        return;
    }
    if (!pl || pl != g.owner) {
        g.node = nullptr;            // it belonged to the other level
        g.held = false;              // (that level's button, nothing to let go here)
        stopSearch("Pathfinder v2 stopped - the level changed", false);
        return;
    }
    if (g.needLoad) { startRun(pl); return; }
    if (g.runDone) { found(pl); return; }
    if (g.runDead) { runEnded(); return; }
}

// The way being tried, as a line in the level (green = held, blue = not held). Redrawn a few times per second.
void draw(PlayLayer* pl) {
    if (!pl || pl != g.owner) return;
    if (!g.on) {
        if (g.node && g.node->isVisible()) g.node->setVisible(false);
        return;
    }
    if (!g.node) {
        g.node = kt::newDrawNode();
        if (!g.node) return;
        pl->m_objectLayer->addChild(g.node, 9997);
    }
    if (!g.node->isVisible()) g.node->setVisible(true);
    if (g.drawn == g.serial) return;
    if ((++g.drawTick % 6) != 0 && g.drawn >= 0) return;
    g.drawn = g.serial;
    g.node->clear();
    int step = std::max(1, g.tps / 60);           // one point per 1/60 s of level time
    int d = static_cast<int>(g.path.size()) - 1;
    int lines = 0;
    for (int i = 0; i <= d && lines < 6000; ++i) {
        auto const& sg = g.path[i];
        if (sg.rec.empty()) continue;
        int last = sg.start + static_cast<int>(sg.rec.size()) - 1;
        int to = i < d ? std::min(g.path[i + 1].start, last) : last;
        ccColor4F col = sg.held ? ccColor4F{0.3f, 1.f, 0.5f, 0.9f} : ccColor4F{0.35f, 0.75f, 1.f, 0.9f};
        CCPoint prev;
        bool have = false;
        for (int t = sg.start; t <= to; t = (t == to || t + step <= to) ? t + step : to) {
            auto const& sn = sg.rec[static_cast<size_t>(t - sg.start)].p[0];
            if (sn.ok) {
                CCPoint pt(sn.x, sn.y);
                if (have) {
                    g.node->drawSegment(prev, pt, 0.8f, col);
                    ++lines;
                }
                prev = pt;
                have = true;
            }
            if (t == to) break;
        }
    }
}

void onLevelExit() {
    g.node = nullptr;                // belongs to the level (it may already be gone)
    if (g.on) {
        clearSearch();
        g.msg = "Stopped - the level was left";
    }
    g.owner = nullptr;
    g.restartAfter = false;
    g.ownReset = false;
}

std::string statusText() {
    if (!g.on) return g.msg;
    int secs = static_cast<int>(std::chrono::duration<float>(std::chrono::steady_clock::now() - g.t0).count());
    return fmt::format("Pathfinder v2: {:.0f}% (best {:.0f}%)  {} tries  {}s", pctOf(g.runX), pctOf(g.bestX), g.runs,
                       secs);
}

} // namespace kt::bot
