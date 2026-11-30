#pragma once
#include <Geode/Geode.hpp>

// X-macro tables: one line per setting, name + default. Saved under the same key.
#define KT_BOOLS(X) \
    X(noclip, false) X(safeMode, true) X(speedhack, false) X(tpsBypass, false) X(showTps, false) \
    X(hitboxes, false) X(playerHitbox, false) X(hitboxTrail, false) X(hitborders, false) \
    X(pathfinder, false) \
    X(layoutMode, false) X(practiceSync, false) \
    X(counterHud, true) X(counterSfx, true) X(ignoreInputs, true) X(counterOverlay, true) X(saveOnFinish, true) X(counterList, false) \
    X(autoclicker, false) X(preciseCount, true) X(hitboxFill, false)
#define KT_FLOATS(X) \
    X(speed, 1.f) X(tps, 240.f) X(hitFill, 0.18f) X(hitBorder, 1.5f) X(trailAlpha, 1.f) X(cps, 10.f) \
    X(btnScale, 0.55f) X(btnX, 0.92f) X(btnY, 0.55f) \
    X(hitLine, 0.35f) X(boxFillAlpha, 1.f)
// window counter colors (0xRRGGBB) for 0-1, 2, 3, 4, 5-6, 7-8, 9-12, 13-16 and 17+ frames (NaN GD look).
// New key names (win1..win9), so the old 10-color settings do not mix into the new groups.
#define KT_INTS(X) X(trailLen, 90) X(pathLen, 90) X(trailTicks, 480) \
    X(win1, 0xFF4D4D) X(win2, 0xFFA040) X(win3, 0xFFF05A) X(win4, 0xFFFFFF) X(win5, 0x7CF08C) \
    X(win6, 0x82C3FF) X(win7, 0x7C7CFF) X(win8, 0xB482FF) X(win9, 0xF57CF5) \
    X(win0, 0xFA4BA0)

struct Cfg {
#define X(n, d) bool n = d;
    KT_BOOLS(X)
#undef X
#define X(n, d) float n = d;
    KT_FLOATS(X)
#undef X
#define X(n, d) int n = d;
    KT_INTS(X)
#undef X

    static Cfg& get();
    void load();
    void save() const;

    // ticks per second the game runs at right now (240 unless Physical TPS is on)
    float currentTps() const { return tpsBypass ? tps : 240.f; }

    // the window groups: 0-1, 2, 3, 4, 5-6, 7-8, 9-12, 13-16, 17+ frames
    static constexpr int kWindowGroups = 9;
    static int windowGroup(int frames) {
        if (frames <= 1) return 0;
        if (frames <= 4) return frames - 1;     // 2 -> 1, 3 -> 2, 4 -> 3
        if (frames <= 6) return 4;
        if (frames <= 8) return 5;
        if (frames <= 12) return 6;
        if (frames <= 16) return 7;
        return 8;
    }
    static char const* windowGroupName(int group) {
        static char const* names[kWindowGroups] = {"0-1", "2", "3", "4", "5-6", "7-8", "9-12", "13-16", "17+"};
        return names[group < 0 ? 0 : group >= kWindowGroups ? kWindowGroups - 1 : group];
    }
    // windows of 0.7 frames or less (measured with decimals) get their own color: pink and red mixed
    static constexpr float kTinyWindow = 0.7f;
    static constexpr int kTinyIndex = kWindowGroups;      // its index in windowColor()
    // the 9 group colors as an array: index 0 = 0-1 frames ... 8 = 17+ frames, 9 = 0.7 or less
    int* windowColor(int group) {
        int* c[kWindowGroups + 1] = {&win1, &win2, &win3, &win4, &win5, &win6, &win7, &win8, &win9, &win0};
        return c[group < 0 ? 0 : group > kWindowGroups ? kWindowGroups : group];
    }
};
