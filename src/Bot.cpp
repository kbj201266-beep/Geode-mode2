// Pathfinder v2: a bot that plays the level by itself until it finds a way to the end. (The old Pathfinder - the
// green / red preview lines - stays as it is, see Path.cpp.)
//
// How it searches (rewritten in v1.10.16 - before, it tried the EARLIEST press first, so every obstacle cost
// hundreds of tries that all held too early, and it mostly just died at the same spot):
//  - A way is a list of switches of player 1's button: press at tick a, let go at tick b, press at c ...
//  - It lets the level run. Where a try dies, the fix is almost always right before the death, so it tries the
//    switch from the tick of the death BACKWARDS (the latest first): a press where it was not holding, a release
//    where it was. When every switch after a piece of the way loses, the switch before it was wrong: it goes
//    back to that one and tries its next tick (a depth-first search).
//  - Only ticks where a switch can change anything are tried: a cube jumps only on the ground or on an orb, a
//    release only matters for the ship / wave / robot / dash orbs / on the ground... In the air one tick right
//    before the landing stands for all the others. Ticks where something happens (a pad, a portal, landing,
//    taking off) are always tried. If that finds nothing at all, it starts over trying every tick.
//  - Flying (ship, wave, UFO, swing), v1.10.19: when going down after a release dies and going up there (the
//    latest press) dies at the same spot too - a saw above, a spike below - the release before was too late. It
//    lets go 1 tick earlier at once, then 2, 3 ... until the player gets past that spot. Before, it first tried
//    every other press after the late release with all their switches (thousands of tries, it seemed to only go
//    up and never back off). Nothing is thrown away: the pieces put aside are tried afterwards like before, if
//    letting go earlier does not get past. (Trying every tick, the last pass, works exactly as before.)
//  - Above 240 TPS every (TPS / 240)-th tick is tried first, the ticks between them afterwards.
//  - It remembers every state a try went through (tick, button, position, speed, y speed, mode, gravity,
//    size...). A try that reaches one of them stops right there - from there it would only repeat what another
//    try already does. Most tries are only a few ticks long that way.
//  - Every try is played by the real game - every block, slope, orb, pad, portal, trigger and moving object -
//    from a practice checkpoint it saved on the way there (only while the button is up), so a try never starts
//    the level over. The first ticks after a checkpoint load are compared with the recorded run; a checkpoint
//    that does not repeat it is thrown away.
//  - Found: "hold as early, let go as late as you can" (like the window counter): every press is moved earlier
//    and every release later (1, 2, 4, 8 ... ticks, then halving) as long as the way stays the same after it
//    (the same state a little later, or the end of the level). Then the whole way is played once from the start.
//  - It runs at your TPS (Physical TPS): another TPS has slightly other physics, so it finds another way.
//  - The way is saved as a new replay "<level> bot" (its clicks and its whole path, one point per tick) and the
//    replay bot (Playback) plays it right away. It can be counted like any replay.
// Not for platformer levels and 2-player levels (the bot has one button).
#include "Common.hpp"
#include "PlayerState.hpp"
#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace geode::prelude;

namespace kt::bot {

namespace {
    using Clock = std::chrono::steady_clock;

    constexpr size_t kMaxCps = 500;           // checkpoints kept at most (older ones are thinned out)
    constexpr int kValidate = 6;              // ticks after a checkpoint load compared with the recorded run
    constexpr int kTableBits = 22;            // tried states remembered: 4 million (32 MB), then it starts over
    constexpr float kCanonSeconds = 90.f;     // "press earlier / let go later" stops after this long
    // back-off (flying): "died at the same spot" = within 1.5 blocks (x) and 1/4 s of the death before
    constexpr float kSameSpotX = 45.f;
    constexpr uint32_t kFlyMask = 0x4Bu;      // flagsOf bits of player 1: ship, UFO, wave, swing
    constexpr float kNoSpot = -1e9f;

    enum class Phase { Search, Canon, Verify };
    enum class End { None, Dead, Covered, Done, Converged, Bad, TooLong };

    struct Snap { float x = 0.f, y = 0.f, rot = 0.f; double yv = 0.0; bool ok = false; };
    // one tick of a run: its state and where the players were
    struct TickRec {
        uint64_t sig = 0;      // the exact state at the start of the tick
        uint64_t qsig = 0;     // the same with positions / y speed rounded a little ("the same state")
        Snap p[2];
        uint32_t fl = 0;       // flags of both players (mode, ground, gravity...) - to spot events
        uint8_t rel = 0;       // 1 = a press can change something here, 2 = a release can
    };
    struct Sw { int tick = 0; bool held = false; };

    struct Cp {
        int tick = 0;
        CheckpointObject* obj = nullptr;      // retained
        PState p1, p2;                        // everything of the players the game's checkpoint forgets
        int owner = 0;                        // search: the segment whose run took it; -1 = on the found way
        bool checked = false;                 // a load from it repeated the recorded run
    };

    // One piece of the way: from the tick of its switch on, the button is held (or not)
    struct Seg {
        int start = 0;                        // tick of the switch (the input happens at the start of this tick)
        bool held = false;
        int end = -1;                         // tick its own run died / stopped, -1 = not run yet
        std::vector<int> cands;               // ticks to try for the switch after it, in order
        size_t next = 0;
        std::vector<TickRec> rec;             // ticks start .. end of its own run
        int kids = 0;                         // switches after it that were run
        // back-off (see backOff): the spot the pieces after this one must get past (kNoSpot = none running), and
        // the pieces after it that were put aside meanwhile - tried once its own switches are used up
        float backX = kNoSpot;
        std::vector<Seg> later;
    };

    // ticks of one canon / verify run
    struct Buf {
        int from = 0, conv = 0;
        bool endReached = false;
        std::vector<uint64_t> sig, qsig;
        std::vector<counter::BotTick> track;
        void clear() {
            sig.clear();
            qsig.clear();
            track.clear();
            conv = 0;
            endReached = false;
        }
    };

    // states already tried: a set of 64-bit keys (open addressing). Full = it starts over (never wrong, only
    // slower: tries are then not stopped early)
    struct Table {
        std::vector<uint64_t> slot;
        size_t used = 0, mask = 0;
        int resets = 0;
        void init() {
            slot.assign(size_t(1) << kTableBits, 0);
            mask = slot.size() - 1;
            used = 0;
        }
        void release() {
            std::vector<uint64_t>().swap(slot);
            used = mask = 0;
        }
        void clear() {
            std::fill(slot.begin(), slot.end(), 0);
            used = 0;
        }
        static uint64_t fix(uint64_t k) { return k ? k : 1; }
        bool has(uint64_t k) const {
            if (slot.empty()) return false;
            k = fix(k);
            for (size_t i = k & mask;; i = (i + 1) & mask) {
                if (slot[i] == k) return true;
                if (slot[i] == 0) return false;
            }
        }
        void add(uint64_t k) {
            if (slot.empty()) return;
            if (used * 10 >= slot.size() * 7) {
                clear();
                ++resets;
                log::info("[bot] memory of tried states was full - started over");
            }
            k = fix(k);
            for (size_t i = k & mask;; i = (i + 1) & mask) {
                if (slot[i] == k) return;
                if (slot[i] == 0) {
                    slot[i] = k;
                    ++used;
                    return;
                }
            }
        }
    };

    struct State {
        bool on = false;
        PlayLayer* owner = nullptr;
        Phase phase = Phase::Search;
        // ---- search ----
        std::vector<Seg> path;
        Table seen;
        bool fullMode = false;                // every tick is tried (the likely ticks found nothing)
        // ---- the found way ----
        std::vector<Sw> fin, finFirst;        // its switches (finFirst: as the search found them)
        int finEnd = 0, firstEnd = 0;         // tick the end was reached
        std::vector<uint64_t> finSig, finQSig;
        std::vector<counter::BotTick> finTrack, firstTrack;
        // moving its switches (canon)
        size_t canonK = 0;
        bool cInit = false;
        int cDir = 1, cOrig = 0, cMax = 0, cGood = 0, cBad = 1, cStep = 1, cTry = 0;
        bool cGallop = true;
        int cMoved = 0, cRuns = 0;
        Clock::time_point canonT0;
        Buf buf, good;
        int verifyTry = 0;                    // 0 = the way with the moved switches, 1 = as the search found it
        // ---- checkpoints ----
        std::vector<Cp> cps;
        // ---- the try running now ----
        std::vector<Sw> sw;                   // its switches
        size_t swIdx = 0;
        int from = 0;                         // its first new tick (recorded / compared from here on)
        int minConv = INT_MAX, maxTick = INT_MAX;
        bool needLoad = false, expectReset = false, runOver = false;
        End endKind = End::None;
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
        // ---- this search ----
        int tps = 240, cpEvery = 60, stride = 1;
        int check = 0;                        // after a checkpoint load: 0 = exact compare, 1 = rounded, 2 = none
        int runs = 0, badCps = 0, goodCps = 0, badTotal = 0, lost = 0, covered = 0;
        int backoffs = 0;                     // releases moved earlier by the back-off (see backOff)
        float bestX = 0.f;
        Clock::time_point t0, rateT, logT;
        int rateRuns = 0;
        float rate = 0.f;
        std::string msg = "Idle";
        // after Stop: the level restarts (not one of your attempts)
        bool restartAfter = false, ownReset = false;
        // drawing
        CCDrawNode* node = nullptr;
        int serial = 0, drawn = -1;
        unsigned drawTick = 0;
    } g;

    float since(Clock::time_point t) { return std::chrono::duration<float>(Clock::now() - t).count(); }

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
    // rounded to 1/64 unit (a block is 30 units)
    uint64_t q(double v) { return std::isfinite(v) ? static_cast<uint64_t>(std::llround(v * 64.0)) : 0x7ff0ULL; }

    unsigned flagsOf(PlayerObject* p) {
        unsigned f = 0;
        int bit = 0;
        auto add = [&](bool b) { f |= (b ? 1u : 0u) << bit++; };
        add(p->m_isShip); add(p->m_isBird); add(p->m_isBall); add(p->m_isDart); add(p->m_isRobot);
        add(p->m_isSpider); add(p->m_isSwing); add(p->m_isUpsideDown); add(p->m_isOnGround); add(p->m_isDashing);
        add(p->m_isSideways); add(p->m_isGoingLeft); add(p->m_isOnSlope); add(p->m_jumpBuffered);
        return f;
    }
    uint64_t playerSig(PlayerObject* p, uint64_t h, bool rounded) {
        auto pos = p->getPosition();
        double yv = static_cast<double>(p->m_yVelocity);
        if (rounded) {
            h = mix(h, q(pos.x));
            h = mix(h, q(pos.y));
            h = mix(h, q(yv));
        } else {
            h = mix(h, bitsF(pos.x));
            h = mix(h, bitsF(pos.y));
            h = mix(h, bitsD(yv));
        }
        h = mix(h, flagsOf(p));
        h = mix(h, bitsF(static_cast<float>(p->m_vehicleSize)));
        h = mix(h, bitsF(static_cast<float>(p->m_playerSpeed)));
        return h;
    }
    // can a press (1) / a release (2) change anything for this player right now? (ship / wave / UFO / swing:
    // always - the UFO and the swing need a release before they can press again)
    uint8_t relOf(PlayerObject* p) {
        bool rings = p->m_touchingRings && p->m_touchingRings->count() > 0;
        bool ground = p->m_isOnGround || p->m_isOnSlope;
        bool fly = p->m_isShip || p->m_isDart || p->m_isBird || p->m_isSwing;
        uint8_t r = 0;
        if (fly || ground || rings) r |= 1;
        if (fly || p->m_isDashing || ground || rings || (p->m_isRobot && !p->m_isOnGround)) r |= 2;
        return r;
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
    TickRec makeRec(PlayLayer* pl, bool dual) {
        TickRec r;
        PlayerObject* p1 = pl->m_player1;
        PlayerObject* p2 = dual ? pl->m_player2 : nullptr;
        r.sig = playerSig(p1, 0x51u, false);
        r.qsig = playerSig(p1, 0x51u, true);
        if (p2) {
            r.sig = playerSig(p2, mix(r.sig, 0x52u), false);
            r.qsig = playerSig(p2, mix(r.qsig, 0x52u), true);
        }
        takeSnap(p1, r.p[0]);
        if (p2) takeSnap(p2, r.p[1]);
        r.fl = flagsOf(p1) | (p2 ? (flagsOf(p2) << 16) : 0u);
        r.rel = static_cast<uint8_t>(relOf(p1) | (p2 ? relOf(p2) : 0));
        return r;
    }
    // something happened between two ticks (mode / gravity / ground changed, a pad or orb, landing): the tick
    // before it is always worth a try
    void markEvent(TickRec& prev, TickRec const& now) {
        bool ev = prev.fl != now.fl;
        for (int j = 0; j < 2 && !ev; ++j)
            if (prev.p[j].ok && now.p[j].ok && std::fabs(prev.p[j].yv - now.p[j].yv) > 1.0) ev = true;
        if (ev) prev.rel |= 3;
    }
    counter::BotTick botTick(TickRec const& r) {
        counter::BotTick b;
        for (int j = 0; j < 2; ++j) {
            b.ok[j] = r.p[j].ok;
            b.x[j] = r.p[j].x;
            b.y[j] = r.p[j].y;
            b.rot[j] = r.p[j].rot;
            b.yv[j] = r.p[j].yv;
        }
        return b;
    }
    // "this state at tick t, the button was `prev` before the tick and is `want` from now on" - a fresh press
    // (an orb, a cube jump) is not the same as a button that was already held
    uint64_t key(int t, bool prev, bool want, TickRec const& r) {
        uint64_t s = g.fullMode ? r.sig : r.qsig;
        return mix(mix(s, static_cast<uint32_t>(t)), 0xB0B0u + (prev ? 2u : 0u) + (want ? 1u : 0u));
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
    template <class F>
    void dropCpsIf(F&& pred) {
        auto it = std::remove_if(g.cps.begin(), g.cps.end(), [&](Cp& c) {
            if (!pred(c)) return false;
            freeCp(c);
            return true;
        });
        g.cps.erase(it, g.cps.end());
    }
    // segment `from` and everything after it left the way: their checkpoints are of no use any more
    void dropCpsFrom(int from) {
        dropCpsIf([&](Cp const& c) { return c.owner >= from; });
    }
    // too many checkpoints: every second one of the older two thirds goes (a try from there just runs longer)
    void thinCps() {
        size_t n = g.cps.size(), old = n * 2 / 3, i = 0;
        dropCpsIf([&](Cp const&) {
            size_t k = i++;
            return k < old && (k % 2) == 1;
        });
    }
    // search: the latest checkpoint on the way to the newest segment (taken by an earlier segment before the way
    // switched away from it)
    int pickCpSearch() {
        int d = static_cast<int>(g.path.size()) - 1;
        int best = -1, bestTick = -1;
        for (int i = 0; i < static_cast<int>(g.cps.size()); ++i) {
            auto const& c = g.cps[i];
            if (!c.obj || c.owner < 0 || c.owner > d - 1) continue;
            if (c.tick > g.path[c.owner + 1].start) continue;
            if (c.tick > bestTick) {
                bestTick = c.tick;
                best = i;
            }
        }
        return best;
    }
    // the found way: the latest checkpoint at or before `maxTick`
    int pickCpFinal(int maxTick) {
        int best = -1, bestTick = -1;
        for (int i = 0; i < static_cast<int>(g.cps.size()); ++i) {
            auto const& c = g.cps[i];
            if (!c.obj || c.owner != -1 || c.tick > maxTick) continue;
            if (c.tick > bestTick) {
                bestTick = c.tick;
                best = i;
            }
        }
        return best;
    }
    // only taken while the button is up: after the load the button is up too, nothing to restore
    void takeCp(PlayLayer* pl, int f, int owner, bool dual) {
        auto cp = pl->createCheckpoint();
        if (!cp) return;
        cp->retain();
        Cp c;
        c.tick = f;
        c.obj = cp;
        c.owner = owner;
        savePlayer(pl->m_player1, c.p1);
        savePlayer(dual ? pl->m_player2 : nullptr, c.p2);
        g.cps.push_back(std::move(c));
    }

    // ---------- run plumbing ----------
    void clearAll() {
        releaseCps();
        std::vector<Seg>().swap(g.path);
        g.seen.release();
        g.fin.clear();
        g.finFirst.clear();
        std::vector<uint64_t>().swap(g.finSig);
        std::vector<uint64_t>().swap(g.finQSig);
        std::vector<counter::BotTick>().swap(g.finTrack);
        std::vector<counter::BotTick>().swap(g.firstTrack);
        g.buf = Buf{};
        g.good = Buf{};
        g.sw.clear();
        g.on = false;
        g.needLoad = g.runOver = g.expectReset = g.injecting = g.alignNext = false;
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
        clearAll();
        g.msg = why;
        g.restartAfter = restart && was && g.owner && PlayLayer::get() == g.owner;
        log::info("[bot] {}", why);
        if (was) Notification::create(why.c_str(), NotificationIcon::Info, 3.f)->show();
    }

    void endRun(End kind, int f) {
        g.runOver = true;
        g.endKind = kind;
        g.runEnd = f;
    }

    // the try is loaded: from checkpoint `cp` (practice respawn) or from the level start (-1)
    void beginRun(PlayLayer* pl, int cp) {
        g.loadCp = cp;
        g.loadTick = cp >= 0 ? g.cps[cp].tick : 0;
        g.swIdx = 0;
        while (g.swIdx < g.sw.size() && g.sw[g.swIdx].tick < g.loadTick) ++g.swIdx;
        g.held = false;
        g.segIdx = 0;
        if (g.phase == Phase::Search) {
            while (g.segIdx + 1 < static_cast<int>(g.path.size()) && g.path[g.segIdx + 1].start <= g.loadTick)
                ++g.segIdx;
        }
        g.runOver = false;
        g.endKind = End::None;
        g.runEnd = 0;
        g.validateLeft = (g.check < 2 && cp >= 0 && !g.cps[cp].checked) ? kValidate : 0;
        g.stallX = -1e9f;
        g.stallTick = g.loadTick;
        g.runX = 0.f;
        g.buf.clear();
        g.buf.from = g.from;
        ++g.runs;
        g.expectReset = true;
        if (cp < 0) {
            pl->resetLevelFromStart();
        } else {
            // a practice respawn at OUR checkpoint (like the window counter): the whole level is reset - orbs,
            // triggers, moving objects - and then the checkpoint is loaded
            auto arr = CCArray::create();
            arr->addObject(g.cps[cp].obj);
            auto oldArr = pl->m_checkpointArray;
            bool oldPractice = pl->m_isPracticeMode;
            pl->m_checkpointArray = arr;
            pl->m_isPracticeMode = true;
            pl->resetLevel();
            pl->m_checkpointArray = oldArr;
            pl->m_isPracticeMode = oldPractice;
        }
        g.expectReset = false;
        // GD's short pause after a respawn runs no physics at all - skipped, it only cost time
        pl->m_resumeTimer = 0;
    }

    // the checkpoint of this try did not repeat the recorded run: it is thrown away, the try runs again from an
    // earlier one. If that happens all the time, the runs are compared rounded, at last not at all.
    void badCheckpoint() {
        ++g.badCps;
        ++g.badTotal;
        if (g.loadCp >= 0 && g.loadCp < static_cast<int>(g.cps.size())) {
            freeCp(g.cps[g.loadCp]);
            g.cps.erase(g.cps.begin() + g.loadCp);
        }
        g.loadCp = -1;
        if (g.check < 2 && g.badCps >= 30 && g.goodCps * 4 < g.badCps) {
            ++g.check;
            log::info("[bot] checkpoints rarely repeat the run exactly ({} of {}) - {}", g.goodCps,
                      g.goodCps + g.badCps, g.check == 1 ? "compared rounded now" : "not compared any more");
            g.badCps = g.goodCps = 0;
        }
        g.needLoad = true;
    }

    bool stalled(float x, int f) {
        // no movement for 10 s of level time (stuck somewhere): counts as lost. Either way counts as movement
        // (reverse portals send the player left).
        if (std::fabs(x - g.stallX) > 30.f) {
            g.stallX = x;
            g.stallTick = f;
            return false;
        }
        return f - g.stallTick > g.tps * 10;
    }

    // ---------- search ----------
    // The ticks to try for the switch after segment s, latest first: where a switch can change something, the
    // last tick before such a stretch, and every tick with an event. Above 240 TPS a coarse pass comes first.
    void buildCands(Seg& s) {
        s.cands.clear();
        s.next = 0;
        int lo = s.start + 1, hi = s.end;
        if (hi < lo) return;
        uint8_t bit = s.held ? 2 : 1;
        auto relevant = [&](int t) {
            size_t i = static_cast<size_t>(t - s.start);
            return g.fullMode || (i < s.rec.size() && (s.rec[i].rel & bit) != 0);
        };
        std::vector<int> fine;
        for (int t = hi; t >= lo; --t) {
            bool rel = relevant(t);
            bool rep = !rel && t + 1 <= hi && relevant(t + 1);
            if (!rel && !rep) continue;
            bool coarse = g.stride <= 1 || rep || ((hi - t) % g.stride) == 0;
            if (coarse) s.cands.push_back(t);
            else fine.push_back(t);
        }
        s.cands.insert(s.cands.end(), fine.begin(), fine.end());
    }

    // every way on from the newest segment loses: it is dropped (its states are already remembered)
    void failTop() {
        int d = static_cast<int>(g.path.size()) - 1;
        dropCpsFrom(d);
        g.path.pop_back();
        ++g.serial;
    }

    // the next switch to try; nothing left = go back one segment
    void pickNext() {
        while (!g.path.empty()) {
            Seg& top = g.path.back();
            while (top.next < top.cands.size()) {
                int c = top.cands[top.next++];
                size_t i = static_cast<size_t>(c - top.start);
                if (i >= top.rec.size()) continue;
                if (g.seen.has(key(c, top.held, !top.held, top.rec[i]))) continue;     // tried already
                Seg child;
                child.start = c;
                child.held = !top.held;
                ++top.kids;
                g.path.push_back(std::move(child));     // (top is not used after this)
                g.needLoad = true;
                ++g.serial;
                return;
            }
            // its own switches are used up: the pieces the back-off put aside come back now (the one that got
            // furthest first) and go on where they stopped - before, they would have been tried right away
            if (!top.later.empty()) {
                size_t pick = 0;
                for (size_t j = 1; j < top.later.size(); ++j) {
                    auto const& a = top.later[j].rec;
                    auto const& b = top.later[pick].rec;
                    if (!a.empty() && (b.empty() || a.back().p[0].x > b.back().p[0].x)) pick = j;
                }
                Seg back = std::move(top.later[pick]);
                top.later.erase(top.later.begin() + static_cast<std::ptrdiff_t>(pick));
                top.backX = kNoSpot;
                g.path.push_back(std::move(back));     // (top is not used after this)
                ++g.serial;
                continue;
            }
            failTop();
        }
        if (!g.fullMode) {
            // the likely ticks found nothing: everything again, every tick tried
            g.fullMode = true;
            g.seen.clear();
            releaseCps();
            g.path.push_back(Seg{});
            g.needLoad = true;
            ++g.serial;
            log::info("[bot] no way with the likely ticks - trying every tick now");
            Notification::create("Pathfinder v2: trying every tick now (slower)", NotificationIcon::Info, 3.f)->show();
            return;
        }
        stopSearch("Pathfinder v2: no way found - every try loses (one button is not enough, or try another TPS)",
                   true);
    }

    float deathX(Seg const& s) { return s.rec.empty() ? 0.f : s.rec.back().p[0].x; }

    // Back-off for flying (v1.10.19, see the top of the file). Called when the run of the newest segment ended.
    //   rel  = a piece that starts with a release (going down), its parent `up` held the button
    //   top  = the latest press tried in `rel` (going up again)
    // Both died at the same spot (going down hit the spike, going up the saw): the release was too late. `rel` is
    // put aside (with everything it still has to try) and `up` tries its next tick - the release 1 tick earlier,
    // the candidates go latest first. Each earlier release is checked the same way, against the FIRST spot, until
    // one gets past it; then the search goes on normally from there. The pieces put aside come back when `up`
    // has nothing else left (pickNext), so nothing the search did before is lost - only the order changes.
    // Returns true if it backed off (the next try is already picked).
    bool backOff(int d, End kind, int e) {
        if (g.fullMode || d < 2) return false;
        Seg& top = g.path[d];
        // a piece after a release ended while a back-off runs at its parent: if it got past the spot, done
        if (!top.held) {
            Seg& up = g.path[d - 1];
            if (up.backX > kNoSpot / 2 && deathX(top) > up.backX + kSameSpotX) {
                up.backX = kNoSpot;
                log::info("[bot] back-off: letting go earlier got past the spot");
            }
            return false;
        }
        Seg& rel = g.path[d - 1];
        Seg& up = g.path[d - 2];
        if (rel.held || rel.kids != 1 || rel.end < 0 || rel.rec.empty() || top.rec.empty()) return false;
        if (kind != End::Dead) return false;                                  // (joined another try: no news)
        if (((rel.rec.back().fl | top.rec.back().fl) & kFlyMask) == 0) return false;     // not flying
        bool running = up.backX > kNoSpot / 2;
        float spot = running ? up.backX : deathX(rel);
        bool same = deathX(top) <= spot + kSameSpotX && deathX(rel) <= spot + kSameSpotX &&
                    (running || (std::fabs(deathX(top) - deathX(rel)) <= kSameSpotX && e - rel.end <= g.tps / 4));
        if (!same) {
            if (running && deathX(top) > spot + kSameSpotX) {
                up.backX = kNoSpot;              // going up from the earlier release got past: done
                log::info("[bot] back-off: got past the spot");
            }
            return false;
        }
        if (!running) up.backX = spot;
        ++g.backoffs;
        failTop();                                   // the press: dead at the spot
        // `rel` is put aside (its checkpoints go, a later try from there starts at an earlier one)
        dropCpsFrom(static_cast<int>(g.path.size()) - 1);
        Seg aside = std::move(g.path.back());
        g.path.pop_back();
        g.path.back().later.push_back(std::move(aside));
        ++g.serial;
        pickNext();                                  // `up`'s next tick: the release 1 tick earlier
        return true;
    }

    void startCanon();

    // the search reached the end of the level: the way is put together from its segments
    void found() {
        int d = static_cast<int>(g.path.size()) - 1;
        int endTick = std::max(g.runEnd, g.path[d].start);
        g.fin.clear();
        for (int i = 1; i <= d; ++i) g.fin.push_back(Sw{g.path[i].start, g.path[i].held});
        g.finEnd = endTick;
        size_t n = static_cast<size_t>(endTick) + 1;
        g.finSig.assign(n, 0);
        g.finQSig.assign(n, 0);
        g.finTrack.assign(n, counter::BotTick{});
        for (int i = 0; i <= d; ++i) {
            auto const& sg = g.path[i];
            int to = i < d ? g.path[i + 1].start - 1 : endTick;
            for (int t = std::max(0, sg.start); t <= to && t <= endTick; ++t) {
                size_t k = static_cast<size_t>(t - sg.start);
                if (k >= sg.rec.size()) break;
                g.finSig[t] = sg.rec[k].sig;
                g.finQSig[t] = sg.rec[k].qsig;
                g.finTrack[t] = botTick(sg.rec[k]);
            }
        }
        g.finFirst = g.fin;
        g.firstTrack = g.finTrack;
        g.firstEnd = endTick;
        // only the checkpoints on the found way stay (for moving its switches)
        dropCpsIf([&](Cp const& c) {
            if (!c.obj || c.owner < 0 || c.owner > d) return true;
            return c.owner < d && c.tick > g.path[c.owner + 1].start;
        });
        for (auto& c : g.cps) c.owner = -1;
        log::info("[bot] found a way at {} TPS: {} switches, {} tries, {:.1f}s ({} bad checkpoints, {} stopped early)",
                  g.tps, g.fin.size(), g.runs, since(g.t0), g.badTotal, g.covered);
        std::vector<Seg>().swap(g.path);
        g.seen.release();
        ++g.serial;
        startCanon();
    }

    void searchEnded(End kind, int e) {
        if (kind == End::Bad) {
            badCheckpoint();
            return;
        }
        if (g.path.empty()) return;
        if (kind == End::Done) {
            found();
            return;
        }
        int d = static_cast<int>(g.path.size()) - 1;
        auto& top = g.path[d];
        if (e < top.start) {
            // died on the way to its own switch: the way there did not repeat (checkpoint drift)
            if (g.loadCp >= 0) {
                badCheckpoint();
                return;
            }
            // even from the level start: this switch can not be tried - it counts as lost
            ++g.lost;
            failTop();
            pickNext();
            return;
        }
        top.end = e;
        size_t len = static_cast<size_t>(e - top.start + 1);
        if (top.rec.size() > len) top.rec.resize(len);
        // its states are remembered: a later try that reaches one of them goes this way from there
        for (size_t i = 0; i < top.rec.size(); ++i) {
            int t = top.start + static_cast<int>(i);
            bool prev = (i == 0 && d > 0) ? !top.held : top.held;
            g.seen.add(key(t, prev, top.held, top.rec[i]));
        }
        buildCands(top);
        ++g.serial;
        if (backOff(d, kind, e)) return;
        pickNext();
    }

    // ---------- found: press earlier / let go later (canon) ----------
    void adopt(std::vector<Sw> sws, std::vector<counter::BotTick> track, int endTick, bool verified) {
        std::vector<counter::Input> inputs;
        int presses = 0;
        for (auto const& s : sws) {
            counter::Input in;
            in.frame = s.tick;
            in.down = s.held;
            in.p1 = true;
            inputs.push_back(in);
            if (s.held) ++presses;
        }
        if (!sws.empty() && sws.back().held) {       // let go at the end
            counter::Input in;
            in.frame = endTick + 1;
            in.down = false;
            in.p1 = true;
            inputs.push_back(in);
        }
        track.resize(static_cast<size_t>(std::max(0, endTick)) + 1);
        int runs = g.runs, tps = g.tps, moved = g.cMoved;
        float secs = since(g.t0);
        releaseHeld();
        clearAll();                        // the checkpoints go before the level restarts
        std::string res = counter::adoptBotReplay(inputs, track, tps);
        g.msg = fmt::format("Found a way: {} presses, {} tries, {:.0f}s{} - {}", presses, runs, secs,
                            verified ? "" : " (not confirmed from the start)", res);
        log::info("[bot] adopted at {} TPS: {} presses, {} switches moved, {} tries, {:.1f}s, checked from the start: "
                  "{} - {}", tps, presses, moved, runs, secs, verified ? "yes" : "no", res);
        Notification::create(g.msg.c_str(), NotificationIcon::Success, 4.f)->show();
        FMODAudioEngine::sharedEngine()->playEffect(std::string("ding_9.wav"_spr), 1.f, 1.f, 1.f);
    }

    void setupVerify() {
        g.sw = g.verifyTry == 0 ? g.fin : g.finFirst;
        g.from = 0;
        g.minConv = g.maxTick = INT_MAX;
        g.needLoad = true;
    }
    void startVerify() {
        g.phase = Phase::Verify;
        g.verifyTry = g.cMoved > 0 ? 0 : 1;
        log::info("[bot] {} of {} switches moved ({} tries) - checking the way from the start", g.cMoved,
                  g.fin.size(), g.cRuns);
        ++g.serial;
        setupVerify();
    }

    // switch canonK: how far it may move. A press moves earlier (not before the release before it), a release
    // later (not after the next press).
    void initSwitch() {
        auto const& s = g.fin[g.canonK];
        int lim;
        if (s.held) lim = g.canonK > 0 ? g.fin[g.canonK - 1].tick + 1 : 1;
        else lim = g.canonK + 1 < g.fin.size() ? g.fin[g.canonK + 1].tick - 1 : g.finEnd;
        g.cDir = s.held ? -1 : 1;
        g.cOrig = s.tick;
        g.cMax = std::max(0, s.held ? s.tick - lim : lim - s.tick);
        g.cGood = 0;
        g.cBad = g.cMax + 1;
        g.cStep = 1;
        g.cGallop = true;
        g.good = Buf{};
        g.cInit = true;
    }
    // the next distance to try: 1, 2, 4, 8 ... while they work, then halving between the last that worked and
    // the first that did not. 0 = done.
    int canonNextDist() {
        if (g.cMax <= 0) return 0;
        if (g.cGallop) {
            int s = std::min(g.cStep, g.cMax);
            if (s > g.cGood && s < g.cBad) return s;
            g.cGallop = false;
        }
        if (g.cBad - g.cGood > 1) return (g.cGood + g.cBad) / 2;
        return 0;
    }
    // the switch is done: the furthest tick that worked is taken, the way's states there are the new ones
    void applySwitch() {
        if (g.cGood > 0 && !g.good.sig.empty()) {
            g.fin[g.canonK].tick = g.cOrig + g.cDir * g.cGood;
            int a = g.good.from, b = g.good.conv;
            if (g.good.endReached) {
                g.finEnd = b - 1;
                size_t n = static_cast<size_t>(b);
                g.finSig.resize(n, 0);
                g.finQSig.resize(n, 0);
                g.finTrack.resize(n);
            }
            for (int t = a; t < b && t - a < static_cast<int>(g.good.sig.size()); ++t) {
                if (t < 0 || t >= static_cast<int>(g.finSig.size())) continue;
                size_t k = static_cast<size_t>(t - a);
                g.finSig[t] = g.good.sig[k];
                g.finQSig[t] = g.good.qsig[k];
                g.finTrack[t] = g.good.track[k];
            }
            // checkpoints inside the changed ticks are not on the way any more
            int endT = g.finEnd;
            dropCpsIf([&](Cp const& c) { return (c.tick > a && c.tick < b) || c.tick > endT; });
            ++g.cMoved;
            ++g.serial;
        }
        g.cInit = false;
        g.good = Buf{};
        ++g.canonK;
    }
    void nextCanon() {
        while (true) {
            if (g.canonK >= g.fin.size() || since(g.canonT0) > kCanonSeconds) {
                if (g.cInit) applySwitch();
                startVerify();
                return;
            }
            if (!g.cInit) initSwitch();
            int s = canonNextDist();
            if (s <= 0) {
                applySwitch();
                continue;
            }
            g.cTry = s;
            int c = g.cOrig + g.cDir * s;
            g.sw = g.fin;
            g.sw[g.canonK].tick = c;
            g.from = std::min(c, g.cOrig);          // the first tick that is different
            g.minConv = std::max(c, g.cOrig);       // from here on the inputs are the same again
            g.maxTick = g.minConv + g.tps * 4;      // no longer than 4 s of level time to come back to the way
            g.needLoad = true;
            return;
        }
    }
    void startCanon() {
        g.phase = Phase::Canon;
        g.canonK = 0;
        g.cInit = false;
        g.cMoved = g.cRuns = 0;
        g.canonT0 = Clock::now();
        nextCanon();
    }
    void canonEnded(End kind, int e) {
        if (kind == End::Bad) {
            badCheckpoint();
            return;
        }
        if (e < g.from && kind != End::Done) {
            if (g.loadCp >= 0) {
                badCheckpoint();
                return;
            }
            g.cBad = g.cGood + 1;                   // the way itself does not repeat here: leave this switch
            g.cGallop = false;
            nextCanon();
            return;
        }
        ++g.cRuns;
        bool ok = kind == End::Converged || kind == End::Done;
        if (ok) {
            g.cGood = g.cTry;
            if (g.cGallop) g.cStep = g.cTry * 2;
            g.good = std::move(g.buf);
            g.good.endReached = kind == End::Done;
            g.good.conv = kind == End::Done ? e + 1 : e;
            g.buf = Buf{};
        } else {
            g.cBad = g.cTry;
            g.cGallop = false;
        }
        nextCanon();
    }

    void verifyEnded(End kind, int e) {
        if (kind == End::Bad) {           // (never: verify runs from the level start)
            g.needLoad = true;
            return;
        }
        if (kind == End::Done) {
            std::vector<Sw> sws = g.sw;
            std::vector<counter::BotTick> track = std::move(g.buf.track);
            adopt(std::move(sws), std::move(track), e, true);
            return;
        }
        log::info("[bot] the way {} did not reach the end from the start (lost at tick {})",
                  g.verifyTry == 0 ? "with the moved switches" : "as found", e);
        if (g.verifyTry == 0) {
            g.verifyTry = 1;
            setupVerify();
            return;
        }
        // not even the way as found repeats from the start (checkpoints that drifted a tiny bit): it is still
        // adopted - the replay bot follows its recorded path tick by tick
        std::vector<Sw> sws = g.finFirst;
        std::vector<counter::BotTick> track = g.firstTrack;
        adopt(std::move(sws), std::move(track), g.firstEnd, false);
    }

    float pctOf(float x) {
        float len = g.owner ? g.owner->m_levelLength : 0.f;
        return len > 1.f ? std::clamp(x / len * 100.f, 0.f, 100.f) : 0.f;
    }

    void progressLog() {
        if (since(g.rateT) >= 1.f) {
            g.rate = static_cast<float>(g.runs - g.rateRuns) / std::max(0.001f, since(g.rateT));
            g.rateRuns = g.runs;
            g.rateT = Clock::now();
        }
        if (since(g.logT) < 5.f) return;
        g.logT = Clock::now();
        if (g.phase == Phase::Search) {
            log::info("[bot] {} tries ({:.0f}/s), now {:.0f}% best {:.0f}%, depth {}, {} checkpoints ({} bad), {} "
                      "stopped early, {} let go earlier, {} states{}", g.runs, g.rate, pctOf(g.runX), pctOf(g.bestX),
                      g.path.size(), g.cps.size(), g.badTotal, g.covered, g.backoffs, g.seen.used,
                      g.fullMode ? ", every tick" : "");
        } else if (g.phase == Phase::Canon) {
            log::info("[bot] moving switches: {} / {} ({} moved, {} tries)", g.canonK, g.fin.size(), g.cMoved, g.cRuns);
        }
    }

    // the tick's recorded state (to compare after a checkpoint load); false = nothing to compare
    bool expectedAt(int f, uint64_t& out) {
        if (g.phase == Phase::Search) {
            while (g.segIdx + 1 < static_cast<int>(g.path.size()) && g.path[g.segIdx + 1].start <= f) ++g.segIdx;
            if (g.segIdx >= static_cast<int>(g.path.size())) return false;
            auto const& seg = g.path[g.segIdx];
            int i = f - seg.start;
            if (i < 0 || i >= static_cast<int>(seg.rec.size())) return false;
            out = g.check == 0 ? seg.rec[i].sig : seg.rec[i].qsig;
            return true;
        }
        if (f < 0 || f >= static_cast<int>(g.finSig.size())) return false;
        out = g.check == 0 ? g.finSig[f] : g.finQSig[f];
        return out != 0;
    }

    // a tick of the try's own part. false = the try is over.
    bool recordTick(PlayLayer* pl, int f, bool want, bool dual) {
        TickRec r = makeRec(pl, dual);
        float x = r.p[0].x;
        if (x > g.runX) g.runX = x;
        if (g.phase == Phase::Search) {
            if (g.path.empty()) return false;
            if (x > g.bestX) g.bestX = x;
            int d = static_cast<int>(g.path.size()) - 1;
            auto& top = g.path[d];
            size_t i = static_cast<size_t>(f - top.start);
            while (top.rec.size() < i) top.rec.push_back(top.rec.empty() ? r : top.rec.back());   // (skipped ticks)
            if (top.rec.size() > i) top.rec.resize(i);
            if (!top.rec.empty()) markEvent(top.rec.back(), r);
            top.rec.push_back(r);
            // another try already went on from this very state: the rest would only repeat it
            if (f > top.start && g.seen.has(key(f, want, want, r))) {
                ++g.covered;
                endRun(End::Covered, f);
                return false;
            }
            if (stalled(x, f)) {
                endRun(End::Dead, f);
                return false;
            }
            // checkpoints along its run (before the input of this tick, only while the button is up)
            if (f >= g.nextCpTick && !g.held) {
                g.nextCpTick = f + g.cpEvery;
                takeCp(pl, f, d, dual);
            }
            return true;
        }
        // moving a switch / checking from the start: the run's own ticks
        size_t i = static_cast<size_t>(f - g.buf.from);
        while (g.buf.sig.size() < i) {
            g.buf.sig.push_back(g.buf.sig.empty() ? r.sig : g.buf.sig.back());
            g.buf.qsig.push_back(g.buf.qsig.empty() ? r.qsig : g.buf.qsig.back());
            g.buf.track.push_back(g.buf.track.empty() ? botTick(r) : g.buf.track.back());
        }
        if (g.buf.sig.size() > i) {
            g.buf.sig.resize(i);
            g.buf.qsig.resize(i);
            g.buf.track.resize(i);
        }
        g.buf.sig.push_back(r.sig);
        g.buf.qsig.push_back(r.qsig);
        g.buf.track.push_back(botTick(r));
        if (g.phase == Phase::Canon) {
            // back on the found way: the moved switch works
            if (f >= g.minConv && f < static_cast<int>(g.finSig.size())) {
                bool same = g.check == 0 ? r.sig == g.finSig[f] : r.qsig == g.finQSig[f];
                if (same) {
                    endRun(End::Converged, f);
                    return false;
                }
            }
            if (f > g.maxTick) {
                endRun(End::TooLong, f);
                return false;
            }
        } else if (stalled(x, f)) {
            endRun(End::Dead, f);
            return false;
        }
        return true;
    }
}

// ================= API =================

bool searching() { return g.on; }
bool busy() { return g.on && (g.needLoad || g.runOver); }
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
    clearAll();
    g.owner = pl;
    g.on = true;
    g.phase = Phase::Search;
    g.fullMode = false;
    g.seen.init();
    g.path.push_back(Seg{});
    double t = Cfg::get().currentTps();
    g.tps = std::isfinite(t) ? static_cast<int>(std::lround(std::clamp(t, 240.0, 1e9))) : 240;
    g.stride = std::max(1, static_cast<int>(std::lround(g.tps / 240.0)));
    // a checkpoint every 1/5 s of level time while the button is up
    g.cpEvery = std::max(30, g.tps / 5);
    g.check = 0;
    g.runs = g.badCps = g.goodCps = g.badTotal = g.lost = g.covered = 0;
    g.backoffs = 0;
    g.cMoved = g.cRuns = 0;
    g.bestX = g.runX = 0.f;
    g.rate = 0.f;
    g.rateRuns = 0;
    g.restartAfter = false;
    g.needLoad = true;
    g.t0 = g.rateT = g.logT = Clock::now();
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
    if (!g.on || g.needLoad || g.runOver) return;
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
    // the button for this tick
    bool want = g.held;
    while (g.swIdx < g.sw.size() && g.sw[g.swIdx].tick <= f) want = g.sw[g.swIdx++].held;

    if (f < g.from) {
        // on the way to the part being tried: the first ticks after the checkpoint must be the recorded ones
        if (g.validateLeft > 0) {
            uint64_t exp = 0;
            if (expectedAt(f, exp)) {
                TickRec r = makeRec(pl, dual);
                if ((g.check == 0 ? r.sig : r.qsig) != exp) {
                    endRun(End::Bad, f);
                    return;
                }
            }
            if (--g.validateLeft == 0 && g.loadCp >= 0 && g.loadCp < static_cast<int>(g.cps.size())) {
                g.cps[g.loadCp].checked = true;
                ++g.goodCps;
            }
        }
    } else if (!recordTick(pl, f, want, dual)) {
        return;                                  // the try is over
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
    if (!g.needLoad && !g.runOver) endRun(End::Dead, g.tick);
    return true;
}

bool onEnd() {
    if (!g.on) return false;
    if (!g.needLoad && !g.runOver) endRun(End::Done, g.tick);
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
    if (g.needLoad) {
        g.needLoad = false;
        if (g.phase == Phase::Search) {
            if (g.path.empty()) return;
            int d = static_cast<int>(g.path.size()) - 1;
            // checkpoints of an earlier, unfinished run of this same segment: its new run takes them again
            dropCpsFrom(d);
            if (g.cps.size() > kMaxCps) thinCps();
            auto& top = g.path.back();
            top.rec.clear();
            top.end = -1;
            top.cands.clear();
            top.next = 0;
            g.sw.clear();
            for (int i = 1; i <= d; ++i) g.sw.push_back(Sw{g.path[i].start, g.path[i].held});
            g.from = top.start;
            g.nextCpTick = top.start;
            g.minConv = g.maxTick = INT_MAX;
            beginRun(pl, pickCpSearch());
        } else if (g.phase == Phase::Canon) {
            beginRun(pl, pickCpFinal(g.from));
        } else {
            beginRun(pl, -1);
        }
        return;
    }
    if (g.runOver) {
        g.runOver = false;
        End k = g.endKind;
        int e = g.runEnd;
        g.endKind = End::None;
        if (g.phase == Phase::Search) searchEnded(k, e);
        else if (g.phase == Phase::Canon) canonEnded(k, e);
        else verifyEnded(k, e);
        if (g.on) progressLog();
    }
}

// The way being tried, as a line in the level (green = held, blue = not held); the found way in gold while its
// switches are moved and it is checked. Redrawn a few times per second.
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
    int lines = 0;
    if (g.phase != Phase::Search) {
        ccColor4F col{1.f, 0.85f, 0.2f, 0.95f};
        CCPoint prev;
        bool have = false;
        int n = static_cast<int>(g.finTrack.size());
        for (int t = 0; t < n && lines < 8000; t += step) {
            auto const& b = g.finTrack[t];
            if (!b.ok[0]) continue;
            CCPoint pt(b.x[0], b.y[0]);
            if (have) {
                g.node->drawSegment(prev, pt, 0.9f, col);
                ++lines;
            }
            prev = pt;
            have = true;
        }
        return;
    }
    int d = static_cast<int>(g.path.size()) - 1;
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
        clearAll();
        g.msg = "Stopped - the level was left";
    }
    g.owner = nullptr;
    g.restartAfter = false;
    g.ownReset = false;
}

std::string statusText() {
    if (!g.on) return g.msg;
    int secs = static_cast<int>(since(g.t0));
    if (g.phase == Phase::Canon)
        return fmt::format("Pathfinder v2: way found - pressing earlier / letting go later {}/{}  {}s", g.canonK,
                           g.fin.size(), secs);
    if (g.phase == Phase::Verify) return fmt::format("Pathfinder v2: way found - checking it from the start  {}s", secs);
    return fmt::format("Pathfinder v2: {:.0f}% (best {:.0f}%)  {} tries  {:.0f}/s  {}s{}", pctOf(g.runX),
                       pctOf(g.bestX), g.runs, g.rate, secs, g.fullMode ? "  every tick" : "");
}

} // namespace kt::bot
