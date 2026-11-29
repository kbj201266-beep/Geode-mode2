#pragma once
#include <Geode/Geode.hpp>

// X-macro tables: one line per setting, name + default. Saved under the same key.
#define KT_BOOLS(X) \
    X(noclip, false) X(safeMode, true) X(speedhack, false) X(tpsBypass, false) X(showTps, false) \
    X(hitboxes, false) X(playerHitbox, false) X(hitboxTrail, false) X(hitborders, false) \
    X(pathfinder, false) \
    X(layoutMode, false) X(practiceSync, false) \
    X(counterHud, true) X(counterSfx, true) X(ignoreInputs, true) X(counterOverlay, true) X(saveOnFinish, true) X(counterList, false) \
    X(autoclicker, false)
#define KT_FLOATS(X) \
    X(speed, 1.f) X(tps, 240.f) X(hitFill, 0.18f) X(hitBorder, 1.5f) X(trailAlpha, 1.f) X(cps, 10.f) \
    X(btnScale, 0.55f) X(btnX, 0.92f) X(btnY, 0.55f)
// window counter colors (0xRRGGBB) for 1, 2, 3, 4, 5, 6, 7, 8, 9-12 and 13+ frames
#define KT_INTS(X) X(trailLen, 90) X(pathLen, 90) \
    X(col1, 0xFF4646) X(col2, 0xFF963C) X(col3, 0xFFE150) X(col4, 0xFFFFFF) X(col5, 0x82F078) \
    X(col6, 0x5ADCAA) X(col7, 0x64D2F0) X(col8, 0x7896FF) X(col9, 0xB478FF) X(col10, 0xFF78D2)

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

    // the 10 window colors as an array: index 0 = 1 frame ... 8 = 9-12 frames, 9 = 13+ frames
    int* windowColor(int bucket) {
        int* c[10] = {&col1, &col2, &col3, &col4, &col5, &col6, &col7, &col8, &col9, &col10};
        return c[bucket < 0 ? 0 : bucket > 9 ? 9 : bucket];
    }
};
