// Pathfinder v2: a bot that plays the level by itself until it finds a way to the end. (The old Pathfinder - the
// green / red preview lines - stays as it is, see Path.cpp.)
//
// How it searches:
//  - A way is a list of switches of player 1's button: press at tick a, let go at tick b, press at c ...
//  - It lets the level run. Where a try dies, the fix is almost always right before the death, so it tries the
//    switch from the tick of the death BACKWARDS (the latest first): a press where it was not holding, a release
//    where it was.
//  - Forward first (v2.0.0): a switch that does not get further than the try before it (it dies before that
//    one's death) is put aside, and the next tick of the same switch is tried first. Only a switch that gets
//    further is followed up right away. Before, every switch was followed up at once with all of its own
//    switches - in a wave thousands of tries around one spot, it looked stuck.
//  - Back when it can't go forward (v2.0.0): when no switch after a piece of the way gets further, the switch
//    before that piece tries its next tick first ("come back and find another way"). After 250 tries without
//    getting a block further it goes back at least 3 blocks before the spot, every time in a row twice as far.
//    Nothing is thrown away: what was put aside is tried afterwards (the one that got furthest first), and
//    only when every way on from a piece loses is that piece given up (a depth-first search, in a better order).
//  - Flying (ship, wave, UFO, swing), v1.10.19: when going down after a release dies and going up there (the
//    latest press) dies at the same spot too - a saw above, a spike below - the release before was too late. It
//    lets go 1 tick earlier at once, then 2, 3 ... until the player gets past that spot.
//  - After a mode change (v2.0.1: a portal to cube, ship, ball, UFO, wave, robot, spider or swing, a size or dual
//    portal, a gravity change that is not a click of the ball / spider / swing): when the tries keep dying at most
//    10 blocks after it (60 tries without getting a block further), the way INTO the portal is tried first: a
//    hold / release in the mode before, right before the portal first, then 1 tick earlier, 2, 3 ... (at most
//    0.75 s before it), then the switch before the portal earlier, tick by tick, and so on (16 switches at most,
//    about 40 tries each; a try that gets further is followed up as usual). As soon as a try gets past the spot,
//    it searches on normally from there. Nothing is thrown away (see "Back when it can't go forward").
//  - Only ticks where a switch can change anything are tried: a cube jumps only on the ground or on an orb, a
//    release only matters for the ship / wave / robot / dash orbs / on the ground... In the air one tick right
//    before the landing stands for all the others. Ticks where something happens (a pad, a portal, landing,
//    taking off) are always tried. If that finds nothing at all, it starts over trying every tick.
//  - Above 240 TPS every (TPS / 240)-th tick is tried first, the ticks between them afterwards.
//  - It remembers every state a try went through (tick, button, position, speed, y speed, mode, gravity,
//    size...). A try that reaches one of them stops right there - from there it would only repeat what another
//    try already does. Most tries are only a few ticks long that way.
//  - Every try is played by the real game - every block, slope, orb, pad, portal, trigger and moving object -
//    from a practice checkpoint it saved on the way there (only while the button is up), so a try never starts
//    the level over. v2.0.0: a checkpoint is only taken on the first tick of one of the game's updates (at 240
//    TPS the game runs 4 ticks per update and does part of its work once per update; a load always starts a
//    new update). Before, checkpoints from the middle of an update were loaded at the start of one, the try
//    went a little differently, and 4 of 5 checkpoints were thrown away - the tries fell back to earlier ones,
//    at last to the level start, and replayed the whole way again and again: "stuck", "not moving".
//  - The way to the switch being tried is compared tick by tick with the recorded one. If it goes differently,
//    nothing is thrown away any more (v2.0.0): the game is right - the recorded way is replaced from there, and
//    if the way dies there now, it is cut where it died and the search goes on from that spot.
//  - Found, v2.0.1: first every click that changes nothing is left out - the way without that press (and its
//    release) must come back to exactly the same state after it, or reach the end; a click that is needed stays.
//    So the bot only clicks where it has to.
//  - Then "hold as early, let go as late as you can" (like the window counter): every press is moved earlier
//    and every release later (1, 2, 4, 8 ... ticks, then halving) as long as the way stays the same after it
//    (the same state a little later, or the end of the level). Then the whole way is played once from the start.
//  - Speed (v2.0.1): the work per drawn frame is sized for ~30 drawn frames per second (before: 70 ms per frame,
//    ~14 per second - it looked laggy), and a try's load (the level reset, the slow part in big levels) only
//    starts when it still fits into the frame (Hooks.cpp, botBurst). The log shows ms per load and ticks per try.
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
    // forward first: a switch "got further" when its try died at least this much (units) after the one before
    constexpr float kGainX = 3.f;
    // back further: this many tries without getting a block further = stuck. It goes back kJumpBase units (3
    // blocks) before the spot, every time in a row twice as far.
    constexpr int kStuckTries = 250;
    constexpr float kJumpBase = 90.f;
    // after a mode change (v2.0.1, see portalStart)
    constexpr int kPortalStuck = 60;          // tries without a block further before it looks for a mode change
    constexpr int kPortalTries = 40;          // tries per switch before the portal (on average, 400 at most)
    constexpr int kPortalSteps = 16;          // switches before one mode change tried at most
    constexpr float kPortalReach = 300.f;     // the mode change is at most 10 blocks before the spot
    constexpr double kPortalBack = 0.75;      // switches at most this many seconds before the portal
    // leaving out needless clicks (v2.0.1, see nextPrune): stops after this long
    constexpr float kPruneSeconds = 30.f;

    enum class Phase { Search, Prune, Canon, Verify };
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
        int run = 0;                          // the try that took it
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
        // back-off (see backOff): the spot the pieces after this one must get past (kNoSpot = none running)
        float backX = kNoSpot;
        // pieces of the way after this one that were put aside (forward first, back-off, back further): each is
        // one segment or several in a row. They are tried once its own switches are used up (see pickNext).
        std::vector<std::vector<Seg>> later;
        bool deadEnd = false;                 // it was put aside as a dead end once (see pickNext)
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
        int verifyTry = 0;                    // 0 = with the moved switches, 1 = needless clicks out, 2 = as found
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
        // ---- v2.0.0 ----
        double step0 = 2.0;                   // GD's progress counter per tick, fixed for the whole search
        bool groupStart = false;              // the next game step is the first of one of the game's updates
        bool atGroup = false;                 // the tick running now is the first of an update
        bool cpAnywhere = false;              // the updates never start on a tick of ours: checkpoints anywhere
        int acts = 0, groupActs = 0, runActs = 0;
        bool anchored = false;                // this try went differently on the way: it is the recorded way now
        int nextCpPre = INT_MAX;              // next checkpoint on the way to the switch being tried
        int reanchors = 0, cuts = 0, deferred = 0, deadEnds = 0, jumps = 0;
        float markX = 0.f;                    // furthest point since the last jump back / cut
        int sinceBest = 0;                    // tries since then without getting a block further
        float bestMark = 0.f, jumpDist = kJumpBase;
        float bestX = 0.f;
        // ---- v2.0.1 ----
        // leaving out needless clicks (prune)
        size_t pruneK = 0;
        int pRemoved = 0, pRuns = 0;
        Clock::time_point pruneT0;
        std::vector<Sw> finPruned;            // the way after that (checked from the start if the moved one fails)
        // after a mode change (see portalStart)
        struct Portal {
            bool on = false;
            int tick = 0, lo = 0, hi = 0;     // the first tick of the new mode; the switches tried: lo .. hi - 1
            float spot = 0.f;                 // where the tries die
            int j = 0, start = 0;             // the piece of the way whose switches are tried: index, start tick
            bool held = false;
            int tries = 0, budget = 0, steps = 0, total = 0;
            float checkedX = -1e9f;           // the spot looked at last (not again for the same spot)
        } portal;
        int portalEps = 0, portalWins = 0;
        // speed: how long a load takes (average: the burst only starts a load that still fits), ticks per try
        double loadEma = 0.0, loadSum = 0.0;
        int loadN = 0, tickN = 0;
        long long tickSum = 0;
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

    // The game's tick right now: GD's progress counter / its step per tick. The step is taken once when the search
    // starts - the step the counter learns could change while the bot loads checkpoints all the time, and every
    // tick number after it would jump.
    int tickNow(GJBaseGameLayer* l) {
        return static_cast<int>(std::floor(static_cast<double>(l->m_gameState.m_currentProgress) / g.step0 + 0.5));
    }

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
        add(p->m_vehicleSize < 0.99f);        // bit 14, v2.0.1: mini (a size portal is an event too)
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
    // player 1's game mode for "after a mode change" (portalStart): ship, UFO, ball, wave, robot, spider, swing
    // (none of them = cube), mini, two players, and gravity - except in the ball, the spider and the swing, where a
    // click flips it
    uint32_t modeOf(TickRec const& r) {
        uint32_t m = r.fl & 0x7Fu;
        if ((m & 0x64u) == 0) m |= r.fl & 0x80u;
        m |= r.fl & 0x4000u;
        if (r.p[1].ok) m |= 0x10000u;
        return m;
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
        c.run = g.runs;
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
        g.finPruned.clear();
        g.portal.on = false;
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
        // moving a switch: the first ticks after a load are compared with the found way. The search compares the
        // whole way to its switch (see prefixTick).
        g.validateLeft = (g.phase != Phase::Search && g.check < 2 && cp >= 0 && !g.cps[cp].checked) ? kValidate : 0;
        g.anchored = false;
        g.nextCpPre = g.loadTick + g.cpEvery;
        g.runActs = 0;
        g.stallX = -1e9f;
        g.stallTick = g.loadTick;
        g.runX = 0.f;
        g.buf.clear();
        g.buf.from = g.from;
        ++g.runs;
        g.expectReset = true;
        auto lt0 = Clock::now();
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
        // how long the load took (the level reset is the slow part of a try in big levels)
        double ms = std::chrono::duration<double, std::milli>(Clock::now() - lt0).count();
        g.loadEma = g.loadEma > 0.0 ? g.loadEma * 0.8 + ms * 0.2 : ms;
        g.loadSum += ms;
        ++g.loadN;
        // GD's short pause after a respawn runs no physics at all - skipped, it only cost time
        pl->m_resumeTimer = 0;
        // the first update after the load runs exactly its ticks (nothing left over from the last try), and it
        // starts on the checkpoint's tick - the checkpoint was taken on the first tick of an update too
        pl->m_extraDelta = 0.0;
        g.groupStart = false;
    }

    // Moving a switch of the found way: the checkpoint of this try did not repeat the found way - it is thrown
    // away, the try runs again from an earlier one. If that happens all the time, the runs are compared rounded
    // (never "not at all" any more: v1.10.17 did that, and then the tries were garbage). The search itself does
    // not throw checkpoints away any more (see reanchor).
    void badCheckpoint() {
        ++g.badCps;
        ++g.badTotal;
        if (g.loadCp >= 0 && g.loadCp < static_cast<int>(g.cps.size())) {
            freeCp(g.cps[g.loadCp]);
            g.cps.erase(g.cps.begin() + g.loadCp);
        }
        g.loadCp = -1;
        if (g.check < 1 && g.badCps >= 30 && g.goodCps * 4 < g.badCps) {
            ++g.check;
            log::info("[bot] checkpoints rarely repeat the found way exactly ({} of {}) - compared rounded now",
                      g.goodCps, g.goodCps + g.badCps);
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

    // checkpoints only on the first tick of one of the game's updates (see the top of the file) - unless the
    // game's updates never start on a tick of ours (then on any tick, like before)
    bool cpTickOk() { return g.atGroup || g.cpAnywhere; }

    // The way to the switch being tried went differently from the recorded one at tick f: the checkpoint it was
    // loaded from (or the level start) does not repeat the run that recorded it. Before, that checkpoint was
    // thrown away and the try started again from an earlier one - again and again, at last from the level start,
    // with the whole way played again every time. Now the game is right: from f on this try IS the recorded way.
    // The checkpoints after the one it started from were taken on the old way and go (this try takes new ones).
    void reanchor(int f) {
        g.anchored = true;
        ++g.reanchors;
        int from = g.loadTick, run = g.runs;
        dropCpsIf([&](Cp const& c) { return c.tick > from && c.run != run; });
        g.loadCp = -1;                  // (the indices moved; the search does not need it any more)
        g.nextCpPre = std::min(g.nextCpPre, f);
        ++g.serial;
    }

    // Search: a tick on the way to the switch being tried, compared with the recorded way. After the first
    // difference the try's own ticks are the recorded way (see reanchor). Checkpoints are taken on the way too
    // (where there are none - the latest one before the switch is the one it was loaded from).
    void prefixTick(PlayLayer* pl, int f, bool dual) {
        while (g.segIdx + 1 < static_cast<int>(g.path.size()) && g.path[static_cast<size_t>(g.segIdx + 1)].start <= f)
            ++g.segIdx;
        if (g.segIdx < 0 || g.segIdx >= static_cast<int>(g.path.size())) return;
        Seg& seg = g.path[static_cast<size_t>(g.segIdx)];
        int i = f - seg.start;
        if (i < 0) return;
        TickRec r = makeRec(pl, dual);
        if (stalled(r.p[0].x, f)) {      // (never on a way that was played before - but never stuck either)
            endRun(End::Dead, f);
            return;
        }
        size_t k = static_cast<size_t>(i);
        if (!g.anchored) {
            bool same = k < seg.rec.size() && (g.fullMode ? seg.rec[k].sig == r.sig : seg.rec[k].qsig == r.qsig);
            if (!same) reanchor(f);
        }
        if (g.anchored) {
            while (seg.rec.size() < k) seg.rec.push_back(seg.rec.empty() ? r : seg.rec.back());
            if (k < seg.rec.size()) seg.rec[k] = r;
            else seg.rec.push_back(r);
            if (k > 0) markEvent(seg.rec[k - 1], seg.rec[k]);
        }
        if (f >= g.nextCpPre && !g.held && cpTickOk()) {
            g.nextCpPre = f + g.cpEvery;
            takeCp(pl, f, g.segIdx, dual);
        }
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

    float deathX(Seg const& s) { return s.rec.empty() ? 0.f : s.rec.back().p[0].x; }
    float startX(Seg const& s) { return s.rec.empty() ? 0.f : s.rec.front().p[0].x; }
    // how far a piece that was put aside got: the furthest end of its segments
    float pieceX(std::vector<Seg> const& p) {
        float x = kNoSpot;
        for (auto const& s : p) x = std::max(x, deathX(s));
        return x;
    }
    float bestLaterX(Seg const& s) {
        float x = kNoSpot;
        for (auto const& p : s.later) x = std::max(x, pieceX(p));
        return x;
    }
    // the newest segment is put aside at the one before it, with everything it still has to try (its
    // checkpoints go: a later try from there starts at an earlier one and takes new ones on the way)
    void putAsideTop() {
        int d = static_cast<int>(g.path.size()) - 1;
        if (d < 1) return;
        dropCpsFrom(d);
        std::vector<Seg> piece;
        piece.push_back(std::move(g.path.back()));
        g.path.pop_back();
        g.path.back().later.push_back(std::move(piece));
        ++g.serial;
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
            // its own switches are used up
            if (!top.later.empty()) {
                // A dead end: nothing after it got further than itself. The switch before it tries its next tick
                // first ("can't go forward: go back and find another way"); it comes back afterwards, and then the
                // pieces it put aside are tried.
                size_t n = g.path.size();
                if (!top.deadEnd && n >= 2 && bestLaterX(top) <= deathX(top) + kGainX &&
                    g.path[n - 2].next < g.path[n - 2].cands.size()) {
                    top.deadEnd = true;
                    ++g.deadEnds;
                    putAsideTop();                      // (top is not used after this)
                    continue;
                }
                // the pieces put aside come back now (the one that got furthest first) and go on where they
                // stopped
                size_t pick = 0;
                for (size_t j = 1; j < top.later.size(); ++j)
                    if (pieceX(top.later[j]) > pieceX(top.later[pick])) pick = j;
                std::vector<Seg> piece = std::move(top.later[pick]);
                top.later.erase(top.later.begin() + static_cast<std::ptrdiff_t>(pick));
                top.backX = kNoSpot;
                if (piece.empty()) continue;
                bool notRun = piece.back().end < 0;
                for (auto& s : piece) g.path.push_back(std::move(s));     // (top is not used after this)
                ++g.serial;
                if (notRun) {                           // (never: pieces are put aside after their run)
                    g.needLoad = true;
                    return;
                }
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

    // The way to the switch being tried died at tick e: the way there went differently from the recorded one (a
    // checkpoint that does not repeat its run, see reanchor). The piece of the way it died in ends there now, the
    // pieces after it are gone, and that piece's switches are tried again (states tried before are skipped).
    // Before, the checkpoint was thrown away and the try loaded an earlier one, again and again - at last from the
    // level start - or, from the level start, the switch was simply given up.
    void truncateAt(int e) {
        int d = static_cast<int>(g.path.size()) - 1;
        if (d < 1) {                    // (never: nothing comes before the first piece)
            g.needLoad = true;
            return;
        }
        int j = 0;
        while (j < d && g.path[static_cast<size_t>(j + 1)].start <= e) ++j;
        if (!g.anchored) reanchor(e);   // (the old way's checkpoints after the load go)
        ++g.cuts;
        dropCpsFrom(j + 1);
        while (static_cast<int>(g.path.size()) > j + 1) g.path.pop_back();
        Seg& s = g.path.back();
        s.end = e;
        size_t len = static_cast<size_t>(std::max(1, e - s.start + 1));
        if (s.rec.size() > len) s.rec.resize(len);
        // pieces put aside after the death can not happen any more
        s.later.erase(std::remove_if(s.later.begin(), s.later.end(),
                                     [&](std::vector<Seg> const& p) { return p.empty() || p.front().start > e; }),
                      s.later.end());
        s.backX = kNoSpot;
        s.kids = 0;
        s.deadEnd = false;
        for (size_t i = 0; i < s.rec.size(); ++i) {
            int t = s.start + static_cast<int>(i);
            bool prev = (i == 0 && j > 0) ? !s.held : s.held;
            g.seen.add(key(t, prev, s.held, s.rec[i]));
        }
        buildCands(s);
        g.markX = 0.f;                  // (the search starts again from a spot further back: not "stuck")
        g.sinceBest = 0;
        ++g.serial;
        pickNext();
    }

    // Back further (see the top of the file): kStuckTries tries without getting a block further. The newest pieces
    // of the way - from the latest switch at least jumpDist before the spot on - are put aside at the piece before
    // them (they come back later, see pickNext), and that piece tries its next tick. Every jump in a row without a
    // new best goes twice as far back. Returns true if it went back (the next try is already picked).
    bool jumpBack() {
        int d = static_cast<int>(g.path.size()) - 1;
        g.sinceBest = 0;                // (nothing to go back to: look again after the next tries)
        if (d < 1) return false;
        float spot = deathX(g.path[static_cast<size_t>(d)]);
        for (int k = d - 1; k >= 0; --k) {
            float sx = startX(g.path[static_cast<size_t>(k + 1)]);
            if (sx > spot - g.jumpDist) continue;
            Seg const& s = g.path[static_cast<size_t>(k)];
            if (s.next >= s.cands.size()) continue;        // nothing left to try there
            std::vector<Seg> piece;
            for (int i = k + 1; i <= d; ++i) piece.push_back(std::move(g.path[static_cast<size_t>(i)]));
            dropCpsFrom(k + 1);
            while (static_cast<int>(g.path.size()) > k + 1) g.path.pop_back();
            g.path.back().later.push_back(std::move(piece));
            ++g.jumps;
            log::info("[bot] no block further in {} tries - going back {:.1f} blocks to try another way",
                      kStuckTries, (spot - sx) / 30.f);
            g.jumpDist = std::min(g.jumpDist * 2.f, 1e7f);
            g.markX = 0.f;
            ++g.serial;
            pickNext();
            return true;
        }
        return false;
    }

    // Forward first (see the top of the file): the newest piece did not get further than the piece before it. It
    // is put aside there (with everything it still has to try), and the piece before it tries its next tick.
    void deferIfNoGain() {
        int d = static_cast<int>(g.path.size()) - 1;
        if (d < 1) return;
        Seg const& top = g.path[static_cast<size_t>(d)];
        if (top.next >= top.cands.size()) return;          // nothing to try after it anyway
        if (deathX(top) > deathX(g.path[static_cast<size_t>(d - 1)]) + kGainX) return;   // it got further: go on
        ++g.deferred;
        putAsideTop();
    }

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
        putAsideTop();                               // `rel`, with everything it still has to try
        pickNext();                                  // `up`'s next tick: the release 1 tick earlier
        return true;
    }

    // ---------- after a mode change (v2.0.1, see the top of the file) ----------
    // the latest mode change on the way tried last, at most kPortalReach before the spot: the first tick of the
    // new mode (-1 = none); atX = where it is
    int findModeChange(float spot, float& atX) {
        int d = static_cast<int>(g.path.size()) - 1;
        bool have = false;
        uint32_t after = 0;
        int afterT = -1, looked = 0;
        float afterX = 0.f;
        for (int j = d; j >= 0; --j) {
            Seg const& s = g.path[static_cast<size_t>(j)];
            if (s.rec.empty()) continue;
            int last = s.start + static_cast<int>(s.rec.size()) - 1;
            if (j < d) last = std::min(last, g.path[static_cast<size_t>(j + 1)].start - 1);
            for (int t = last; t >= s.start; --t) {
                TickRec const& r = s.rec[static_cast<size_t>(t - s.start)];
                float x = r.p[0].x;
                if (x < spot - kPortalReach || ++looked > g.tps * 6) return -1;
                uint32_t m = modeOf(r);
                if (have && m != after && x <= spot) {
                    atX = afterX;
                    return afterT;
                }
                have = true;
                after = m;
                afterT = t;
                afterX = x;
            }
        }
        return -1;
    }

    void portalEnd(bool ok) {
        auto& E = g.portal;
        if (!E.on) return;
        E.on = false;
        if (ok) ++g.portalWins;
        log::info("[bot] mode change at tick {}: {} ({} tries)", E.tick,
                  ok ? "a way into it got past the spot" : "the switches before it did not help - searching on as usual",
                  E.total);
    }

    // the switch at tick c after piece s was tried already (or can not be tried there)
    bool triedSwitch(Seg const& s, int c) {
        if (c <= s.start) return true;
        size_t i = static_cast<size_t>(c - s.start);
        return i >= s.rec.size() || g.seen.has(key(c, s.held, !s.held, s.rec[i]));
    }

    // Piece j of the way: its switches from E.lo to hi - 1 come first, the latest first (hi = the portal, or the
    // switch after it on the way - that one earlier), and the pieces after it are put aside (they come back later,
    // see pickNext). None left there: the piece before it, with its switch as the new hi. Returns true if the next
    // try is picked.
    bool portalLevel(int j, int hi) {
        auto& E = g.portal;
        while (true) {
            if (j < 0 || E.steps >= kPortalSteps || hi <= E.lo) {
                portalEnd(false);
                return false;
            }
            ++E.steps;
            Seg& s = g.path[static_cast<size_t>(j)];
            auto first = s.cands.begin() + static_cast<std::ptrdiff_t>(std::min(s.next, s.cands.size()));
            auto mid = std::stable_partition(first, s.cands.end(),
                                             [&](int c) { return c >= E.lo && c < hi && !triedSwitch(s, c); });
            std::sort(first, mid, [](int a, int b) { return a > b; });
            int n = static_cast<int>(mid - first);
            if (n == 0) {
                hi = s.start;               // nothing left here: the switch that started this piece, earlier
                --j;
                continue;
            }
            int d = static_cast<int>(g.path.size()) - 1;
            if (d > j) {
                std::vector<Seg> piece;
                for (int i = j + 1; i <= d; ++i) piece.push_back(std::move(g.path[static_cast<size_t>(i)]));
                dropCpsFrom(j + 1);
                while (static_cast<int>(g.path.size()) > j + 1) g.path.pop_back();
                g.path.back().later.push_back(std::move(piece));
            }
            E.j = j;
            E.start = s.start;
            E.held = s.held;
            E.hi = hi;
            E.tries = 0;
            E.budget = std::clamp(kPortalTries * n, kPortalTries, 400);
            log::info("[bot] mode change at tick {}: {} earlier - {} ticks to try before tick {}", E.tick,
                      s.held ? "letting go" : "holding", n, hi);
            ++g.serial;
            pickNext();
            return true;
        }
    }

    // Stuck for a while at most 10 blocks after a mode change: the way into it is tried first (see the top of the
    // file). Returns true if the next try is picked.
    bool portalStart(int d) {
        if (g.sinceBest < kPortalStuck || d < 0) return false;
        float spot = g.markX;
        if (std::fabs(spot - g.portal.checkedX) <= 30.f) return false;            // (looked at this spot already)
        if (deathX(g.path[static_cast<size_t>(d)]) < spot - 60.f) return false;  // (this try did not get there)
        g.portal.checkedX = spot;
        float atX = 0.f;
        int P = findModeChange(spot, atX);
        if (P < 0) return false;
        int k = d;                                  // the piece the mode change is in: the latest switch before it
        while (k > 0 && g.path[static_cast<size_t>(k)].start >= P) --k;
        auto& E = g.portal;
        E.on = true;
        E.tick = P;
        E.lo = std::max(1, P - static_cast<int>(std::lround(kPortalBack * g.tps)));
        E.spot = spot;
        E.steps = E.total = 0;
        ++g.portalEps;
        log::info("[bot] {} tries without a block further, {:.1f} blocks after a mode change (tick {}) - the way into "
                  "it is tried first", g.sinceBest, (spot - atX) / 30.f, P);
        return portalLevel(k, P);
    }

    // A try ended while the way into a mode change is tried. Returns true if it picked the next try itself.
    bool portalStep(int d) {
        auto& E = g.portal;
        if (g.runX > E.spot + 30.f) {               // got past the spot: the search goes on from here as usual
            portalEnd(true);
            return false;
        }
        int j = E.j;
        if (j >= static_cast<int>(g.path.size()) || g.path[static_cast<size_t>(j)].start != E.start ||
            g.path[static_cast<size_t>(j)].held != E.held) {
            portalEnd(false);                       // (the search left that piece: everything after it was tried)
            return false;
        }
        ++E.total;
        Seg const& s = g.path[static_cast<size_t>(j)];
        bool left = false;                          // switches before the portal still to try there
        for (size_t i = s.next; i < s.cands.size(); ++i) {
            int c = s.cands[i];
            if (c < E.lo || c >= E.hi) break;       // (they come first, see portalLevel)
            if (!triedSwitch(s, c)) {
                left = true;
                break;
            }
        }
        bool gained = d == j + 1 && deathX(g.path[static_cast<size_t>(d)]) > deathX(s) + kGainX;
        if (++E.tries < E.budget && (left || d > j + 1 || gained)) return false;   // on as usual after piece j
        int hi = s.start;                           // next: the switch that started piece j, earlier
        return portalLevel(j - 1, hi);
    }

    void startCanon();
    void startPrune();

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
        g.portal.on = false;
        ++g.serial;
        startPrune();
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
        // stuck? (no block further than the furthest point since the last jump back / cut)
        if (g.runX > g.markX + 30.f) {
            g.markX = g.runX;
            g.sinceBest = 0;
        } else {
            ++g.sinceBest;
        }
        if (g.bestX > g.bestMark + 30.f) {          // a new best: the next jump back is a short one again
            g.bestMark = g.bestX;
            g.jumpDist = kJumpBase;
        }
        int d = static_cast<int>(g.path.size()) - 1;
        auto& top = g.path[static_cast<size_t>(d)];
        if (e < top.start) {
            // died on the way to its own switch: the way there went differently - it is cut where it died
            truncateAt(e);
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
        // stuck after a mode change (v2.0.1): the way into it first (see portalStart)
        if (g.portal.on ? portalStep(d) : portalStart(d)) return;
        if (!g.portal.on) {
            if (backOff(d, kind, e)) return;
            if (g.sinceBest >= kStuckTries && jumpBack()) return;
        }
        deferIfNoGain();
        pickNext();
    }

    // ---------- found: leave out the clicks that change nothing (v2.0.1) ----------
    // Two switches next to each other are left out together - a press and its release, or a release and the press
    // after it (one long hold instead of two): one click less either way. The last switch alone only if it is a
    // press held to the end. That only stays if the way without them comes back to exactly the same state after
    // them (within 2 s of level time) or reaches the end - a click that is needed is never taken away.
    void nextPrune() {
        size_t n = g.fin.size();
        while (g.pruneK < n && since(g.pruneT0) <= kPruneSeconds) {
            size_t k = g.pruneK;
            bool pair = k + 1 < n;
            if (!pair && !g.fin[k].held) break;            // (a last release alone: no click less)
            g.sw.clear();
            for (size_t i = 0; i < n; ++i)
                if (i != k && !(pair && i == k + 1)) g.sw.push_back(g.fin[i]);
            g.from = g.fin[k].tick;                         // the first tick that is different
            if (pair) {
                g.minConv = g.fin[k + 1].tick;              // from here on the inputs are the same again
                g.maxTick = g.minConv + g.tps * 2;
            } else {
                g.minConv = INT_MAX;                        // (only the end counts)
                g.maxTick = g.finEnd + g.tps;
            }
            g.needLoad = true;
            return;
        }
        log::info("[bot] {} needless clicks left out ({} tries, {:.1f}s) - {} switches left", g.pRemoved, g.pRuns,
                  since(g.pruneT0), g.fin.size());
        g.finPruned = g.fin;
        startCanon();
    }
    void startPrune() {
        g.phase = Phase::Prune;
        g.pruneK = 0;
        g.pRemoved = g.pRuns = 0;
        g.pruneT0 = Clock::now();
        ++g.serial;
        nextPrune();
    }
    void pruneEnded(End kind, int e) {
        if (kind == End::Bad) {
            badCheckpoint();
            return;
        }
        if (e < g.from && kind != End::Done) {
            if (g.loadCp >= 0) {
                badCheckpoint();
                return;
            }
            ++g.pruneK;                                 // the way itself does not repeat here: these clicks stay
            nextPrune();
            return;
        }
        ++g.pRuns;
        if (kind == End::Converged || kind == End::Done) {
            size_t k = g.pruneK;
            bool pair = k + 1 < g.fin.size();
            int a = g.from, b = kind == End::Done ? e + 1 : e;
            if (kind == End::Done) {
                g.finEnd = e;
                size_t n = static_cast<size_t>(b);
                g.finSig.resize(n, 0);
                g.finQSig.resize(n, 0);
                g.finTrack.resize(n);
            }
            // the ticks that changed are the ones of this try now
            for (int t = a; t < b && t - a < static_cast<int>(g.buf.sig.size()); ++t) {
                if (t < 0 || t >= static_cast<int>(g.finSig.size())) continue;
                size_t i = static_cast<size_t>(t - a);
                g.finSig[t] = g.buf.sig[i];
                g.finQSig[t] = g.buf.qsig[i];
                g.finTrack[t] = g.buf.track[i];
            }
            int endT = g.finEnd;
            dropCpsIf([&](Cp const& c) { return (c.tick > a && c.tick < b) || c.tick > endT; });
            g.fin.erase(g.fin.begin() + static_cast<std::ptrdiff_t>(k),
                        g.fin.begin() + static_cast<std::ptrdiff_t>(k + (pair ? 2 : 1)));
            while (!g.fin.empty() && g.fin.back().tick > g.finEnd) g.fin.pop_back();   // (after the end)
            ++g.pRemoved;
            ++g.serial;
            // (pruneK stays: the switch that comes next now is tried together with the one after it)
        } else {
            ++g.pruneK;                                 // needed: they stay
        }
        nextPrune();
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
        int runs = g.runs, tps = g.tps;
        int moved = g.verifyTry == 0 ? g.cMoved : 0, pruned = g.verifyTry < 2 ? g.pRemoved : 0;
        float secs = since(g.t0);
        releaseHeld();
        clearAll();                        // the checkpoints go before the level restarts
        std::string res = counter::adoptBotReplay(inputs, track, tps);
        g.msg = fmt::format("Found a way: {} presses, {} tries, {:.0f}s{} - {}", presses, runs, secs,
                            verified ? "" : " (not confirmed from the start)", res);
        log::info("[bot] adopted at {} TPS: {} presses ({} needless clicks left out), {} switches moved, {} tries, "
                  "{:.1f}s, checked from the start: {} - {}", tps, presses, pruned, moved, runs, secs,
                  verified ? "yes" : "no", res);
        Notification::create(g.msg.c_str(), NotificationIcon::Success, 4.f)->show();
        FMODAudioEngine::sharedEngine()->playEffect(std::string("ding_9.wav"_spr), 1.f, 1.f, 1.f);
    }

    // the way checked from the start: 0 = with the moved switches, 1 = without the needless clicks (not moved),
    // 2 = as the search found it
    void setupVerify() {
        g.sw = g.verifyTry == 0 ? g.fin : g.verifyTry == 1 ? g.finPruned : g.finFirst;
        g.from = 0;
        g.minConv = g.maxTick = INT_MAX;
        g.needLoad = true;
    }
    void startVerify() {
        g.phase = Phase::Verify;
        g.verifyTry = g.cMoved > 0 ? 0 : g.pRemoved > 0 ? 1 : 2;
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
            while (!g.fin.empty() && g.fin.back().tick > g.finEnd) g.fin.pop_back();   // (after the end)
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
                  g.verifyTry == 0 ? "with the moved switches"
                                   : g.verifyTry == 1 ? "without the needless clicks" : "as found", e);
        if (g.verifyTry < 2) {
            g.verifyTry = g.verifyTry == 0 && g.pRemoved > 0 ? 1 : 2;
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
        // since the last line: ms per load (the level reset of a try), ticks per try
        double msLoad = g.loadN > 0 ? g.loadSum / g.loadN : 0.0;
        double perTry = g.tickN > 0 ? static_cast<double>(g.tickSum) / g.tickN : 0.0;
        g.loadSum = 0.0;
        g.loadN = 0;
        g.tickSum = 0;
        g.tickN = 0;
        if (g.phase == Phase::Search) {
            log::info("[bot] {} tries ({:.0f}/s, {:.1f} ms per load, {:.0f} ticks per try), now {:.0f}% best {:.0f}%, "
                      "depth {}, {} checkpoints, {} stopped early, {} put aside, {} dead ends, {} back further, {} let "
                      "go earlier, {} mode changes ({} got past), {} went differently ({} cut), {} states{}", g.runs,
                      g.rate, msLoad, perTry, pctOf(g.runX), pctOf(g.bestX), g.path.size(), g.cps.size(), g.covered,
                      g.deferred, g.deadEnds, g.jumps, g.backoffs, g.portalEps, g.portalWins, g.reanchors, g.cuts,
                      g.seen.used, g.fullMode ? ", every tick" : "");
        } else if (g.phase == Phase::Prune) {
            log::info("[bot] leaving out needless clicks: {} / {} ({} left out, {} tries, {:.1f} ms per load)",
                      g.pruneK, g.fin.size(), g.pRemoved, g.pRuns, msLoad);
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
            // checkpoints along its run (before the input of this tick, only while the button is up, only on the
            // first tick of one of the game's updates)
            if (f >= g.nextCpTick && !g.held && cpTickOk()) {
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
        if (g.phase == Phase::Canon || g.phase == Phase::Prune) {
            // back on the found way: the moved switch works / the clicks left out were not needed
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
bool loadPending() { return g.on && g.needLoad; }
double loadMs() { return g.loadEma; }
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
    g.pRemoved = g.pRuns = 0;
    g.portal = decltype(g.portal){};
    g.portalEps = g.portalWins = 0;
    g.loadEma = g.loadSum = 0.0;
    g.loadN = g.tickN = 0;
    g.tickSum = 0;
    g.bestX = g.runX = 0.f;
    g.rate = 0.f;
    g.rateRuns = 0;
    // the tick numbers of this search: GD's progress counter per tick as the counter measured it while you played
    // (2 at 240 TPS), fixed from now on (see tickNow)
    {
        double st = counter::progStep();
        if (!std::isfinite(st) || st < 0.25) st = 2.0;
        double whole = std::round(st);
        if (whole >= 1.0 && std::fabs(st - whole) < 0.1) st = whole;
        g.step0 = st;
    }
    g.groupStart = g.atGroup = g.cpAnywhere = g.anchored = false;
    g.acts = g.groupActs = g.runActs = 0;
    g.nextCpPre = INT_MAX;
    g.reanchors = g.cuts = g.deferred = g.deadEnds = g.jumps = 0;
    g.markX = g.bestMark = 0.f;
    g.sinceBest = 0;
    g.jumpDist = kJumpBase;
    g.restartAfter = false;
    g.needLoad = true;
    g.t0 = g.rateT = g.logT = Clock::now();
    g.msg = "Searching";
    ++g.serial;
    log::info("[bot] search started at {} TPS (progress step {:.3f})", g.tps, g.step0);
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
        g.shift = g.loadTick - tickNow(pl);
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

void onUpdateStart() { g.groupStart = true; }

void beforeStep(GJBaseGameLayer* l) {
    // the first game step of an update (see onUpdateStart / the top of the file)
    bool first = g.groupStart;
    g.groupStart = false;
    if (!g.on || g.needLoad || g.runOver) return;
    auto pl = PlayLayer::get();
    if (!pl || pl != g.owner || static_cast<GJBaseGameLayer*>(pl) != l || !pl->m_player1) return;
    if (g.alignNext) {
        g.alignNext = false;
        g.shift = g.loadTick - tickNow(l);
    }
    int f = tickNow(l) + g.shift;
    if (f < g.nextTick) return;                  // the same tick (a second step call inside it)
    g.nextTick = f + 1;
    g.tick = f;
    // Checkpoints only on the first tick of an update. If the game's updates never start on a tick of ours (the
    // first tick of every try does not count - a load always starts there), they are taken anywhere instead.
    g.atGroup = first;
    if (g.runActs++ > 0) {
        ++g.acts;
        if (first) ++g.groupActs;
        if (!g.cpAnywhere && g.groupActs == 0 && g.acts >= 64) {
            g.cpAnywhere = true;
            log::warn("[bot] the game's updates do not start on a tick here - checkpoints are taken on any tick");
        }
    }
    bool dual = pl->m_gameState.m_isDualMode && pl->m_player2;
    // the button for this tick
    bool want = g.held;
    while (g.swIdx < g.sw.size() && g.sw[g.swIdx].tick <= f) want = g.sw[g.swIdx++].held;

    if (f < g.from && g.phase == Phase::Search) {
        // on the way to the switch being tried: compared with the recorded way (a different way is taken over)
        prefixTick(pl, f, dual);
        if (g.runOver) return;                   // (stuck on the way)
    } else if (f < g.from) {
        // moving a switch: the first ticks after the checkpoint must be the recorded ones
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
        } else if (g.phase == Phase::Canon || g.phase == Phase::Prune) {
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
        g.tickSum += std::max(0, e - g.loadTick);
        ++g.tickN;
        if (g.phase == Phase::Search) searchEnded(k, e);
        else if (g.phase == Phase::Prune) pruneEnded(k, e);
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
    if (g.phase == Phase::Prune)
        return fmt::format("Pathfinder v2: way found - leaving out needless clicks {}/{} ({} out)  {}s", g.pruneK,
                           g.fin.size(), g.pRemoved, secs);
    if (g.phase == Phase::Canon)
        return fmt::format("Pathfinder v2: way found - pressing earlier / letting go later {}/{}  {}s", g.canonK,
                           g.fin.size(), secs);
    if (g.phase == Phase::Verify) return fmt::format("Pathfinder v2: way found - checking it from the start  {}s", secs);
    return fmt::format("Pathfinder v2: {:.0f}% (best {:.0f}%)  {} tries  {:.0f}/s  {}s{}", pctOf(g.runX),
                       pctOf(g.bestX), g.runs, g.rate, secs, g.fullMode ? "  every tick" : "");
}

} // namespace kt::bot
