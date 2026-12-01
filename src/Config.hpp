#pragma once
#include <Geode/Geode.hpp>

// X-macro tables: one line per setting, name + default. Saved under the same key.
#define KT_BOOLS(X) \
    X(noclip, false) X(safeMode, true) X(speedhack, false) X(tpsBypass, false) X(showTps, false) \
    X(hitboxes, false) X(playerHitbox, false) X(hitboxTrail, false) X(hitborders, false) \
    X(pathfinder, false) \
    X(layoutMode, false) X(practiceSync, false) \
    X(counterHud, true) X(counterSfx, true) X(ignoreInputs, true) X(counterOverlay, true) X(saveOnFinish, true) X(counterList, false) \
    X(autoclicker, false) X(preciseCount, true) X(hitboxFill, false) X(showCps, true)
#define KT_FLOATS(X) \
    X(speed, 1.f) X(tps, 240.f) X(hitFill, 0.18f) X(hitBorder, 1.5f) X(trailAlpha, 1.f) X(cps, 10.f) \
    X(btnScale, 0.55f) X(btnX, 0.92f) X(btnY, 0.55f) \
    X(hitLine, 0.35f) X(boxFillAlpha, 1.f)
// window counter colors (0xRRGGBB) for windows of 0-1, 1-2, 2-3, 3-4, 4-5, 5-6, 6-8, 8-10 and 10+ frames - the
// colors of NaN's CBF window counter legend (taken from its picture). New key names (cbf1..cbf9), so older color
// settings for other groups do not mix in.
#define KT_INTS(X) X(trailLen, 90) X(pathLen, 90) X(trailTicks, 480) \
    X(cbf1, 0xF34D86) X(cbf2, 0xF34F53) X(cbf3, 0xEFAF5F) X(cbf4, 0xF4F789) X(cbf5, 0x96F198) \
    X(cbf6, 0x93F4F3) X(cbf7, 0x79B6F3) X(cbf8, 0x7872F3) X(cbf9, 0xB072F3)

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

    // The window groups of NaN's CBF counter, by the window LENGTH in frames (with decimals):
    //   0-1, 1-2, 2-3, 3-4, 4-5, 5-6, 6-8, 8-10, 10+   (0.77 -> "0-1", 1.13 -> "1-2" ...)
    // Colors, sounds and the results list all use these groups.
    static constexpr int kWindowGroups = 9;
    static constexpr float kGroupLo[kWindowGroups] = {0.f, 1.f, 2.f, 3.f, 4.f, 5.f, 6.f, 8.f, 10.f};
    static int windowGroupOf(float len) {
        for (int g = kWindowGroups - 1; g > 0; --g) if (len >= kGroupLo[g]) return g;
        return 0;
    }
    // A window without decimals (whole frames only: W frames work) counts as W - 0.5: 1 -> "0-1", 2 -> "1-2" ...
    static float groupLength(int frames, float exact) {
        return exact > 0.f ? exact : static_cast<float>(frames) - 0.5f;
    }
    static int windowGroup(int frames, float exact = -1.f) { return windowGroupOf(groupLength(frames, exact)); }
    static char const* windowGroupName(int group) {
        static char const* names[kWindowGroups] = {"0-1", "1-2", "2-3", "3-4", "4-5", "5-6", "6-8", "8-10", "10+"};
        return names[group < 0 ? 0 : group >= kWindowGroups ? kWindowGroups - 1 : group];
    }
    // the 9 group colors as an array: index 0 = 0-1 frames ... 8 = 10+ frames
    int* windowColor(int group) {
        int* c[kWindowGroups] = {&cbf1, &cbf2, &cbf3, &cbf4, &cbf5, &cbf6, &cbf7, &cbf8, &cbf9};
        return c[group < 0 ? 0 : group >= kWindowGroups ? kWindowGroups - 1 : group];
    }
};
