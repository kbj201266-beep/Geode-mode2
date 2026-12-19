#include "Config.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {
    // bands are saved as text: "v1" and then one line per band "lo|hi|color|sound|on|name"
    std::string writeBands(std::vector<Band> const& bands) {
        std::string out = "v1";
        char buf[96];
        for (auto& b : bands) {
            std::snprintf(buf, sizeof buf, "\n%g|%g|%d|%d|%d|", b.lo, b.hi, b.color, b.sound, b.on ? 1 : 0);
            out += buf;
            for (char ch : b.name) if (ch != '\n' && ch != '\r' && ch != '|') out += ch;
        }
        return out;
    }

    std::vector<Band> readBands(std::string const& text) {
        std::vector<Band> out;
        size_t pos = text.find('\n');
        while (pos != std::string::npos && pos < text.size()) {
            size_t end = text.find('\n', pos + 1);
            std::string line = text.substr(pos + 1, end == std::string::npos ? std::string::npos : end - pos - 1);
            pos = end;
            // five numbers, then the name (the rest of the line)
            std::vector<std::string> parts;
            size_t start = 0;
            for (int i = 0; i < 5; ++i) {
                size_t bar = line.find('|', start);
                if (bar == std::string::npos) break;
                parts.push_back(line.substr(start, bar - start));
                start = bar + 1;
            }
            if (parts.size() < 5) continue;
            Band b;
            b.lo = std::strtof(parts[0].c_str(), nullptr);
            b.hi = std::strtof(parts[1].c_str(), nullptr);
            b.color = std::atoi(parts[2].c_str()) & 0xFFFFFF;
            b.sound = std::clamp(std::atoi(parts[3].c_str()), 0, 9);
            b.on = std::atoi(parts[4].c_str()) != 0;
            b.name = line.substr(start);
            out.push_back(b);
        }
        return out;
    }
}

std::string Band::label() const {
    if (!name.empty()) return name;
    char b[48];
    if (hi > lo) std::snprintf(b, sizeof b, "%g-%g", lo, hi);
    else std::snprintf(b, sizeof b, "%g", lo);
    return b;
}

Cfg& Cfg::get() {
    static Cfg c;
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        c.load();
    }
    return c;
}

void Cfg::load() {
    auto m = geode::Mod::get();
#define X(n, d) n = m->getSavedValue<decltype(n)>(#n, d);
    KT_BOOLS(X)
    KT_FLOATS(X)
    KT_INTS(X)
    KT_STRINGS(X)
#undef X
    auto text = m->getSavedValue<std::string>("bands", "");
    if (text.rfind("v1", 0) == 0) {
        bands = readBands(text);
    } else {
        // first start with bands: the old 9 window groups, with the colors you had picked for them
        bands = defaultBands();
        int const* old[9] = {&cbf1, &cbf2, &cbf3, &cbf4, &cbf5, &cbf6, &cbf7, &cbf8, &cbf9};
        for (size_t i = 0; i < bands.size() && i < 9; ++i) bands[i].color = *old[i] & 0xFFFFFF;
    }
    // v2.0.4: three band lists. Band 1 is the list you had ("bands"), Band 2 NaN's CBF groups, Band 3 your own.
    bandStore[0] = bands;
    for (int k = 1; k < kBandSets; ++k) {
        auto t = m->getSavedValue<std::string>(k == 1 ? "bands2" : "bands3", "");
        bandStore[k] = t.rfind("v1", 0) == 0 ? readBands(t) : bandSetDefault(k);
    }
    bandSet = std::clamp(bandSet, 0, kBandSets - 1);
    bands = bandStore[bandSet];
    decFrames = std::clamp(decFrames, 0, kMaxDecimals);
    decMs = std::clamp(decMs, 0, kMaxDecimals);
    decHz = std::clamp(decHz, 0, kMaxDecimals);
}

void Cfg::save() const {
    auto m = geode::Mod::get();
#define X(n, d) m->setSavedValue<decltype(n)>(#n, n);
    KT_BOOLS(X)
    KT_FLOATS(X)
    KT_INTS(X)
    KT_STRINGS(X)
#undef X
    // the list in use is saved in its own slot, the other two as they are
    auto listOf = [&](int k) -> std::vector<Band> const& { return k == bandSet ? bands : bandStore[k]; };
    m->setSavedValue<std::string>("bands", writeBands(listOf(0)));
    m->setSavedValue<std::string>("bands2", writeBands(listOf(1)));
    m->setSavedValue<std::string>("bands3", writeBands(listOf(2)));
    // Write to disk now. Otherwise settings only reach the disk when the game closes normally - on a phone the
    // game is usually swiped away, so changes (like TPS back to 240) were lost and the old value came back.
    (void)m->saveData();
}

// The window groups of NaN's CBF counter as the starting band list: 0-1, 1-2, 2-3, 3-4, 4-5, 5-6, 6-8, 8-10, 10+
// frames, sounds 1..9.
std::vector<Band> Cfg::defaultBands() {
    struct D {
        float lo, hi;
        int color;
        char const* name;
    };
    static const D d[] = {{0.f, 1.f, 0xF34D86, "0-1"},  {1.f, 2.f, 0xF34F53, "1-2"},   {2.f, 3.f, 0xEFAF5F, "2-3"},
                          {3.f, 4.f, 0xF4F789, "3-4"},  {4.f, 5.f, 0x96F198, "4-5"},   {5.f, 6.f, 0x93F4F3, "5-6"},
                          {6.f, 8.f, 0x79B6F3, "6-8"},  {8.f, 10.f, 0x7872F3, "8-10"}, {10.f, 100000.f, 0xB072F3, "10+"}};
    std::vector<Band> v;
    int sound = 1;
    for (auto& x : d) {
        Band b;
        b.lo = x.lo;
        b.hi = x.hi;
        b.color = x.color;
        b.sound = sound++;
        b.name = x.name;
        v.push_back(b);
    }
    return v;
}

// Band 1 and Band 2 start as NaN's CBF groups, Band 3 (your own) starts empty
std::vector<Band> Cfg::bandSetDefault(int set) { return set == 2 ? std::vector<Band>{} : defaultBands(); }

void Cfg::selectBandSet(int set) {
    set = std::clamp(set, 0, kBandSets - 1);
    bandStore[std::clamp(bandSet, 0, kBandSets - 1)] = bands;
    bandSet = set;
    bands = bandStore[set];
}

void Cfg::resetBands() { bands = bandSetDefault(bandSet); }

void Cfg::sortBands() {
    std::stable_sort(bands.begin(), bands.end(), [](Band const& a, Band const& b) { return a.lo < b.lo; });
}

int Cfg::bandOf(float frames) const {
    for (size_t i = 0; i < bands.size(); ++i) {
        if (bands[i].on && bands[i].contains(frames)) return static_cast<int>(i);
    }
    return -1;
}

int Cfg::colorBandOf(float frames) const {
    int b = bandOf(frames);
    if (b >= 0) return b;
    int best = -1;
    float bestD = 1e30f;
    for (size_t i = 0; i < bands.size(); ++i) {
        auto const& x = bands[i];
        if (!x.on) continue;
        float d = frames < x.lo ? x.lo - frames : frames - x.top();      // distance to the band's range
        if (d < bestD) {
            bestD = d;
            best = static_cast<int>(i);
        }
    }
    return best;
}

// v2.0.3: the ring color as a gradient. Inside its band a window runs from the band's color (at the band's start)
// to the next band's color (at its end): 1.000 is the 1-2 color, 1.500 half way to the 2-3 color, 1.999 almost
// the 2-3 color. Whole frames (no decimals measured), the last band and one-frame bands ("2 - 2") keep the band's
// own color.
int Cfg::windowColor(int ticks, float exactTicks) const {
    int b = colorBandFor(ticks, exactTicks);
    int col = bandColor(b);
    // v2.0.4: "Gradient" off (the default) - the ring has exactly its band's color, like the band list
    if (!ringGradient || !(exactTicks > 0.f) || b < 0 || b >= static_cast<int>(bands.size())) return col;
    auto const& band = bands[static_cast<size_t>(b)];
    if (!(band.hi > band.lo)) return col;
    int nb = -1;                                  // the next switched-on band above it
    for (size_t i = 0; i < bands.size(); ++i) {
        auto const& x = bands[i];
        if (!x.on || static_cast<int>(i) == b || !(x.lo > band.lo)) continue;
        if (nb < 0 || x.lo < bands[static_cast<size_t>(nb)].lo) nb = static_cast<int>(i);
    }
    if (nb < 0) return col;
    float len = toFrames(exactTicks);
    float t = (len - band.lo) / (band.hi - band.lo);
    if (!std::isfinite(t)) return col;
    t = std::clamp(t, 0.f, 1.f);
    int c2 = bands[static_cast<size_t>(nb)].color;
    auto ch = [&](int sh) {
        float a = static_cast<float>((col >> sh) & 0xFF);
        float z = static_cast<float>((c2 >> sh) & 0xFF);
        return static_cast<int>(std::lround(a + (z - a) * t)) & 0xFF;
    };
    return (ch(16) << 16) | (ch(8) << 8) | ch(0);
}

std::string* Cfg::multiLabelRef(int n) {
    switch (n) {
        case 2: return &multi2;
        case 3: return &multi3;
        case 4: return &multi4;
        case 5: return &multi5;
        case 6: return &multi6;
        case 7: return &multi7;
        case 8: return &multi8;
        case 9: return &multi9;
        case 10: return &multi10;
        default: return nullptr;
    }
}

std::string Cfg::multiLabel(int n) const {
    if (n > 10) n = 10;
    auto p = const_cast<Cfg*>(this)->multiLabelRef(n);
    return p ? *p : std::string();
}

std::string Cfg::num(double v, int decimals) {
    char b[64];
    std::snprintf(b, sizeof b, "%.*f", std::clamp(decimals, 0, kMaxDecimals), v);
    return b;
}

long long Cfg::displayKey() const {
    unsigned long long k = 1469598103ULL;     // unsigned: the hash may wrap around
    auto mix = [&k](long long v) { k = k * 1099511ULL + static_cast<unsigned long long>(v) + 7ULL; };
    for (auto& b : bands) {
        mix(static_cast<long long>(b.lo * 1000.f));
        mix(static_cast<long long>(b.hi * 1000.f));
        mix(b.color);
        mix(b.sound);
        mix(b.on ? 1 : 2);
        for (char ch : b.name) mix(ch);
    }
    mix(bandSet);
    mix(ringGradient ? 3 : 4);
    mix(decFrames);
    mix(decMs);
    mix(decHz);
    mix(frameTps);
    mix(tpsBypass ? static_cast<long long>(tps) : 240);
    mix(multiOn ? 1 : 2);
    mix(multiGap);
    mix(preciseCount ? 1 : 2);
    mix(showFree ? 1 : 2);
    for (int n = 2; n <= 10; ++n)
        for (char ch : multiLabel(n)) mix(ch);
    return static_cast<long long>(k & 0x7FFFFFFFFFFFFFFFULL);
}
