#pragma once
#include <Geode/Geode.hpp>
#include <string>
#include <vector>

// X-macro tables: one line per setting, name + default. Saved under the same key.
#define KT_BOOLS(X) \
    X(noclip, false) X(safeMode, true) X(speedhack, false) X(tpsBypass, false) X(showTps, false) \
    X(hitboxes, false) X(playerHitbox, false) X(hitboxTrail, false) X(hitborders, false) \
    X(pathfinder, false) \
    X(layoutMode, false) X(practiceSync, false) \
    X(counterHud, true) X(counterSfx, true) X(ignoreInputs, true) X(counterOverlay, true) X(saveOnFinish, true) X(counterList, false) \
    X(autoclicker, false) X(preciseCount, true) X(hitboxFill, false) X(showCps, true) \
    X(multiOn, true) X(unlockIcons, false) X(showFree, true) X(deathHitboxes, true) X(ringGradient, false)
// ringGradient = "Gradient" (Bands window, v2.0.4): rings / numbers fade towards the next band's color. Off (the
// default): every ring has exactly its band's color - the same color as in the band list and the results list.
// deathHitboxes = "Hitboxes on death": when you die the hitboxes (objects + player) appear, also with "Hitboxes"
// off. It replaces GD's own automatic hitboxes on death (off = no hitboxes when you die).
// preciseCount = "CBF Count": windows measured between frames (decimals). Off: whole frames only, also for
// replays that were counted with it (shown without decimals right away, no new count needed).
// showFree = "Count every click": 25+ frame windows (free inputs) are shown too ("25+"), nothing is skipped.
#define KT_FLOATS(X) \
    X(speed, 1.f) X(tps, 240.f) X(hitFill, 0.18f) X(hitBorder, 1.5f) X(trailAlpha, 1.f) X(cps, 10.f) \
    X(btnScale, 0.55f) X(btnX, 0.92f) X(btnY, 0.55f) \
    X(hitLine, 0.35f) X(boxFillAlpha, 1.f)
// cbf1..cbf9: the colors of the old fixed window groups. Only read once, to give the first band list the colors
// you had picked. decFrames / decMs / decHz: decimals shown (0-10, v2.0.1: before 0-3; more frame / ms decimals
// also make the counter measure the decimal edges finer, see Counter.cpp refineSteps). frameTps: the frames of a window are counted
// at this TPS (0 = the game's TPS). multiGap: presses this many frames apart or less count as one multi-press.
#define KT_INTS(X) X(trailLen, 90) X(pathLen, 90) X(trailTicks, 480) \
    X(cbf1, 0xF34D86) X(cbf2, 0xF34F53) X(cbf3, 0xEFAF5F) X(cbf4, 0xF4F789) X(cbf5, 0x96F198) \
    X(cbf6, 0x93F4F3) X(cbf7, 0x79B6F3) X(cbf8, 0x7872F3) X(cbf9, 0xB072F3) \
    X(decFrames, 2) X(decMs, 2) X(decHz, 0) X(frameTps, 0) X(multiGap, 0) X(bandSet, 0)
// bandSet (v2.0.4): which band list is used - 0 = Band 1 (your list as it was), 1 = Band 2 (CBF, NaN's CBF
// groups), 2 = Band 3 (your own, starts empty)
// labels shown for 2, 3 ... 10 presses on the same frame (multi-press, "dongta")
#define KT_STRINGS(X) \
    X(multi2, "2x") X(multi3, "3x") X(multi4, "4x") X(multi5, "5x") X(multi6, "6x") \
    X(multi7, "7x") X(multi8, "8x") X(multi9, "9x") X(multi10, "10x")

// One band of the window counter (like the band list of a counter): every window whose length (in frames, with
// decimals) is in [lo, hi) gets this band's color, name and sound. A band with hi <= lo is one whole frame:
// "2 - 2" = 2.00 up to 2.99. The first switched-on band (in list order) that fits wins.
struct Band {
    float lo = 0.f;
    float hi = 1.f;
    int color = 0xFFFFFF;     // 0xRRGGBB
    int sound = 0;            // 1..9 = sound 1..9 (your 1.wav .. 9.wav, else the built-in one), 0 = silent
    bool on = true;
    std::string name;         // shown in the list and the legend; empty = "lo-hi"
    float top() const { return hi > lo ? hi : lo + 1.f; }
    bool contains(float len) const { return len >= lo && len < top(); }
    std::string label() const;
};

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
#define X(n, d) std::string n = d;
    KT_STRINGS(X)
#undef X
    std::vector<Band> bands;                // the band list in use (= bandStore[bandSet] while it is edited)
    std::vector<Band> bandStore[3];         // Band 1 / 2 / 3 (v2.0.4); the one in use lives in `bands`
    static constexpr int kBandSets = 3;
    void selectBandSet(int set);            // keeps the list in use, then switches to that one
    static std::vector<Band> bandSetDefault(int set);

    static Cfg& get();
    void load();
    void save() const;

    // ticks per second the game runs at right now (240 unless Physical TPS is on)
    float currentTps() const { return tpsBypass ? tps : 240.f; }
    // Not saved: the TPS the loaded replay was recorded / counted at (set by the counter, 0 = none). Its windows
    // are lengths in ITS ticks. Before, they were turned into frames with the game's TPS of the moment - after a
    // count your own Physical TPS comes back, and every window then showed a wrong number.
    float countTps = 0.f;
    float windowTps() const { return countTps >= 1.f ? countTps : currentTps(); }
    // the TPS the frames of a window are counted at ("Frames counted at", 0 = 240). Before, 0 meant the game's
    // TPS, so at 480 TPS every window showed twice the number; now a window is the same number at any TPS.
    float frameBase() const { return frameTps > 0 ? static_cast<float>(frameTps) : 240.f; }
    // a length in the replay's ticks as frames at frameBase()
    float toFrames(float ticks) const { return ticks * frameBase() / windowTps(); }
    // the same in double, for the numbers shown with up to 10 decimals (a float only holds about 7 digits)
    double framesOf(double ticks) const {
        return ticks * static_cast<double>(frameBase()) / static_cast<double>(windowTps());
    }

    // The band of a window (index into bands, -1 = no band fits). A window without decimals (whole frames only:
    // W frames work) counts as W - 0.5: 1 -> "0-1", 2 -> "1-2" ...
    static float groupLength(int frames, float exact) {
        return exact > 0.f ? exact : static_cast<float>(frames) - 0.5f;
    }
    int bandOf(float frames) const;
    int bandFor(int ticks, float exactTicks = -1.f) const { return bandOf(toFrames(groupLength(ticks, exactTicks))); }
    // the band whose COLOR a window gets: its band, or - when it falls into a gap of the band list (no switched-on
    // band covers it) - the nearest band. Before, such a window was drawn white.
    int colorBandOf(float frames) const;
    int colorBandFor(int ticks, float exactTicks = -1.f) const {
        return colorBandOf(toFrames(groupLength(ticks, exactTicks)));
    }
    int bandColor(int band) const { return band >= 0 && band < static_cast<int>(bands.size()) ? bands[band].color : 0xFFFFFF; }
    // the color of a window's ring / number: its band's color, with decimals a gradient towards the next band
    // (v2.0.3, see Config.cpp)
    int windowColor(int ticks, float exactTicks = -1.f) const;

    static std::vector<Band> defaultBands();
    void resetBands();
    void sortBands();

    // the label for n presses on the same frame (2..10), "" = none
    std::string multiLabel(int n) const;
    std::string* multiLabelRef(int n);

    // a number with 0 .. 10 decimals ("Frame decimals" ...)
    static constexpr int kMaxDecimals = 10;
    static std::string num(double v, int decimals);

    // changes whenever something that the overlay shows changes (bands, decimals, labels)
    long long displayKey() const;
};
