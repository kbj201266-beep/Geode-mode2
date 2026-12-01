// Window counter overlay (Antic's Counter / NaN Counter look):
//  - while counting: the paths of the trials (white = survived, red = died), "Counting.. 10/26 / ETA ~51s",
//    and a donut ring for every press / release the moment its window is finished - one by one.
//  - while playing (yourself or the bot): the run's path, and the donut rings appear one by one as you reach
//    each press / release. Top right: the window of the last one, in frames and milliseconds (2 decimals).
//  - "Show Results List": the 0-1:, 1-2:, 2-3:, ... 10+: list on the left. It also counts up one by one: while counting
//    it grows with every finished window, while playing with every press / release you reach.
//
// Performance: nothing here is rebuilt every frame. Nodes are created once per level and kept as pointers,
// rings / list / text only change when something new happened, everything drawn in the level is split into
// chunks along x and only the chunks near the player are visible (re-checked only when the player enters
// another chunk).
#include "Common.hpp"
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <map>

using namespace geode::prelude;

namespace kt::view {

namespace {
    constexpr float kChunk = 480.f;

    // window groups and their colors like NaN's CBF counter: 0-1, 1-2, 2-3, 3-4, 4-5, 5-6, 6-8, 8-10, 10+
    // frames, by the window length with decimals. The groups live in Config.hpp (the sounds use the same
    // groups). The colors are set in the Window counter tab (tap a color to change it).
    constexpr int kBucketCount = Cfg::kWindowGroups;

    int bucketOf(int w, float exact = -1.f) { return Cfg::windowGroup(w, exact); }
    std::string bucketLabel(int b) { return std::string(Cfg::windowGroupName(b)) + ":"; }
    ccColor3B bucketColor(int b) {
        int v = *Cfg::get().windowColor(b);
        return {static_cast<GLubyte>((v >> 16) & 0xFF), static_cast<GLubyte>((v >> 8) & 0xFF),
                static_cast<GLubyte>(v & 0xFF)};
    }
    ccColor3B colorFor(int w, float exact = -1.f) { return bucketColor(bucketOf(w, exact)); }
    // the window as text: with 2 decimals when they were measured, else whole frames
    std::string windowText(int w, float exact) {
        if (exact > 0.001f) {
            char b[16];
            std::snprintf(b, sizeof b, "%.2f", exact);
            return b;
        }
        return std::to_string(w);
    }
    // changes whenever a color is changed in the menu (then rings and the list are drawn again)
    long long colorKey() {
        long long k = 0;
        for (int b = 0; b < kBucketCount; ++b) k = k * 31 + *Cfg::get().windowColor(b);
        return k;
    }
    ccColor4F c4(ccColor3B c, float a = 1.f) { return {c.r / 255.f, c.g / 255.f, c.b / 255.f, a}; }

    // thick ring ("donut")
    void donut(CCDrawNode* n, CCPoint c, float r, float thick, ccColor4F col) {
        constexpr int seg = 20;
        CCPoint prev(c.x + r, c.y);
        for (int i = 1; i <= seg; ++i) {
            float a = 6.2831853f * i / seg;
            CCPoint p(c.x + r * std::cos(a), c.y + r * std::sin(a));
            n->drawSegment(prev, p, thick / 2.f, col);
            prev = p;
        }
    }

    CCLabelBMFont* label(CCNode* parent, std::string const& s, CCPoint pos, float scale, ccColor3B col, CCPoint anchor) {
        auto l = CCLabelBMFont::create(s.c_str(), "bigFont.fnt");
        l->setScale(scale);
        l->setColor(col);
        l->setAnchorPoint(anchor);
        l->setPosition(pos);
        parent->addChild(l);
        return l;
    }

    float tickMs() {
        auto& c = Cfg::get();
        return 1000.f / (c.tpsBypass ? c.tps : 240.f);
    }

    void drop(CCNode*& n) {
        if (n) n->removeFromParentAndCleanup(true);
        n = nullptr;
    }

    // ---- chunked node: one child per 480px of the level, only nearby chunks are visible ----
    struct Chunk {
        CCNode* node;
        CCDrawNode* draw;
    };
    struct Chunked {
        std::map<int, Chunk> chunks;
        bool dirty = true;
        int lastChunk = INT_MIN;
        Chunk& at(CCNode* root, float x) {
            int i = static_cast<int>(std::floor(x / kChunk));
            auto it = chunks.find(i);
            if (it != chunks.end()) return it->second;
            auto node = CCNode::create();
            auto draw = kt::newDrawNode();
            node->addChild(draw);
            root->addChild(node);
            dirty = true;
            return chunks[i] = Chunk{node, draw};
        }
        void clear() {
            chunks.clear();
            dirty = true;
            lastChunk = INT_MIN;
        }
        void cull(PlayLayer* pl) {
            float px = pl->m_player1 ? pl->m_player1->getPositionX() : 0.f;
            int cur = static_cast<int>(std::floor(px / kChunk));
            if (!dirty && cur == lastChunk) return;
            dirty = false;
            lastChunk = cur;
            int span = static_cast<int>(CCDirector::get()->getWinSize().width * 1.5f / kChunk) + 1;
            for (auto& [i, c] : chunks) c.node->setVisible(i >= cur - span && i <= cur + span);
        }
    };

    CCNode* newRoot(CCNode* parent, int z) {
        auto root = CCNode::create();
        parent->addChild(root, z);
        return root;
    }

    PlayLayer* g_layer = nullptr;

    // ---- the run's path ----
    CCNode* g_pathRoot = nullptr;
    Chunked g_pathCh;
    size_t g_pathSize = 0;
    CCPoint g_pathEnd;

    void updatePath(PlayLayer* pl, bool show) {
        auto& path = counter::pathPoints();
        if (!show || counter::baselineRunning() || path.size() < 2) {
            if (g_pathRoot) { drop(g_pathRoot); g_pathCh.clear(); }
            return;
        }
        // the path only changes when a replay is loaded or counted, so this almost never rebuilds
        if (!g_pathRoot || g_pathSize != path.size() || !g_pathEnd.equals(path.back())) {
            drop(g_pathRoot);
            g_pathCh.clear();
            g_pathRoot = newRoot(pl->m_objectLayer, 9996);
            ccColor4F line{1.f, 1.f, 1.f, 0.85f};
            for (size_t i = 1; i < path.size(); ++i) g_pathCh.at(g_pathRoot, path[i - 1].x).draw->drawSegment(path[i - 1], path[i], 1.1f, line);
            g_pathSize = path.size();
            g_pathEnd = path.back();
        }
        g_pathCh.cull(pl);
    }

    // ---- donut rings, added one by one ----
    CCNode* g_ringsRoot = nullptr;
    Chunked g_ringsCh;
    bool g_ringsCounting = false;
    size_t g_ringsShown = 0;
    int g_ringsVersion = -1;
    std::vector<counter::Cue> g_countList;     // counted so far (refreshed only when something got counted)
    int g_countListVersion = -1;

    void addRing(counter::Cue const& c) {
        if (c.pos.x < -1e8f) return;     // no position known (old replay): number only shows top right
        auto col = colorFor(c.window, c.exact);
        auto& chunk = g_ringsCh.at(g_ringsRoot, c.pos.x);
        float r = c.release ? 6.f : 9.f;
        float thick = c.release ? 2.6f : 3.6f;
        // black edge outside and inside the colored ring (like the reference): a wider black ring underneath
        donut(chunk.draw, c.pos, r, thick + 2.4f, {0.f, 0.f, 0.f, 1.f});
        donut(chunk.draw, c.pos, r, thick, c4(col, 1.f));
        label(chunk.node, windowText(c.window, c.exact), c.pos + ccp(-(r + 4.f), 0.f), c.release ? 0.3f : 0.4f, col,
              {1.f, 0.5f});
    }

    void updateRings(PlayLayer* pl, bool show) {
        if (!show) {
            if (g_ringsRoot) { drop(g_ringsRoot); g_ringsCh.clear(); }
            return;
        }
        bool counting = counter::isCounting();
        std::vector<counter::Cue> const* list;
        size_t n;
        if (counting) {
            if (g_countListVersion != counter::version()) {
                g_countList = counter::countedCues();
                g_countListVersion = counter::version();
            }
            list = &g_countList;
            n = list->size();
        } else {
            list = &counter::cues();
            n = std::min(counter::cueCursor(), list->size());
        }
        bool reset = !g_ringsRoot || g_ringsCounting != counting || n < g_ringsShown ||
                     (!counting && g_ringsVersion != counter::version());
        if (reset) {
            drop(g_ringsRoot);
            g_ringsCh.clear();
            g_ringsRoot = newRoot(pl->m_objectLayer, 9998);
            g_ringsShown = 0;
            g_ringsCounting = counting;
            g_ringsVersion = counter::version();
        }
        for (size_t i = g_ringsShown; i < n; ++i) addRing((*list)[i]);
        g_ringsShown = n;
        g_ringsCh.cull(pl);
    }

    // ---- bottom right: the last reached window and the refresh rate (Hz) you need to hit it ----
    // A window of w ticks at T TPS lasts w / T seconds; your inputs arrive once per frame, so you need at
    // least T / w frames per second (Hz) to be sure one of them lands inside it.
    CCLabelBMFont* g_last = nullptr;
    int g_lastShown = -2;
    int g_lastVersion = -1;

    void updateLast(PlayLayer* pl, bool show) {
        int idx = counter::lastCue();
        auto& all = counter::cues();
        if (!show || idx < 0 || idx >= static_cast<int>(all.size())) {
            if (g_last && g_last->isVisible()) g_last->setVisible(false);
            g_lastShown = -2;
            return;
        }
        if (!g_last) {
            auto win = CCDirector::get()->getWinSize();
            g_last = CCLabelBMFont::create("", "bigFont.fnt");
            g_last->setScale(0.45f);
            g_last->setAnchorPoint({1.f, 0.f});
            g_last->setAlignment(kCCTextAlignmentRight);
            g_last->setPosition({win.width - 8.f, 52.f});     // bottom right, above the small info text
            pl->m_uiLayer->addChild(g_last, 95);
            g_lastShown = -2;
        }
        if (!g_last->isVisible()) g_last->setVisible(true);
        if (idx == g_lastShown && g_lastVersion == counter::version()) return;
        g_lastShown = idx;
        g_lastVersion = counter::version();
        auto& c = all[idx];
        char buf[128];
        float tps = Cfg::get().currentTps();
        // Like NaN's CBF counter: the whole-frame window (frames at the TPS, like its "7 frames") and the exact
        // window with 3 decimals (measured between frames to 1/1024 frame, like its "(6.812) w/ CBF"), its length
        // in ms, the click rate that is sure to hit it (Hz = 1 / length = TPS / frames), and how far you may be
        // early / late. Without decimals (they could not be measured) whole frames only.
        float len = c.exact > 0.001f ? c.exact : static_cast<float>(std::max(1, c.window));
        if (c.exact > 0.001f) {
            char edges[48] = "";
            if (c.earlyEdge >= 0.f && c.lateEdge >= 0.f)
                std::snprintf(edges, sizeof edges, "\n-%.3f / +%.3f", c.earlyEdge, c.lateEdge);
            std::snprintf(buf, sizeof buf, "%s%df  (%.3f)\n%.2f ms\n%.0f Hz%s", c.release ? "release " : "", c.window,
                          len, len * tickMs(), tps / len, edges);
        } else {
            std::snprintf(buf, sizeof buf, "%s%df\n%.2f ms\n%.0f Hz", c.release ? "release " : "", c.window,
                          len * tickMs(), tps / len);
        }
        g_last->setString(buf);
        g_last->setColor(colorFor(c.window, c.exact));
    }

    // ---- title card after a count (like NaN's CBF counter videos) ----
    // Black screen: the level's name on the left, the colorful legend of the window groups on the right
    // ("4-5 Frames (<60Hz FP)" / "(16.7-20.8ms)"), biggest group at the top. A few seconds, then it fades out -
    // and only then the level starts (the counter holds the game until the card calls releaseCardHold).
    bool buildTitleCard(PlayLayer* pl) {
        auto scene = CCDirector::get()->getRunningScene();
        if (!scene || !pl) return false;
        if (auto old = scene->getChildByID("kt-title-card")) old->removeFromParentAndCleanup(true);
        auto win = CCDirector::get()->getWinSize();
        auto card = CCLayerColor::create({0, 0, 0, 255});
        card->setID("kt-title-card");
        card->setCascadeOpacityEnabled(true);

        std::string name = pl->m_level ? std::string(pl->m_level->m_levelName) : std::string();
        auto title = CCLabelBMFont::create(name.c_str(), "bigFont.fnt");
        title->setAnchorPoint({0.f, 0.5f});
        title->setPosition({win.width * 0.05f, win.height * 0.6f});
        float maxW = win.width * 0.40f;
        title->setScale(std::min(1.1f, maxW / std::max(1.f, title->getContentSize().width)));
        card->addChild(title);

        float tps = Cfg::get().currentTps();
        float msPer = 1000.f / tps;
        constexpr int n = Cfg::kWindowGroups;
        float step = (win.height - 24.f) / (n * 2);
        float y = win.height - 12.f - step / 2.f;
        for (int g = n - 1; g >= 0; --g) {
            float lo = Cfg::kGroupLo[g];
            bool last = g == n - 1;
            float hi = last ? 0.f : Cfg::kGroupLo[g + 1];
            char l1[96], l2[64];
            if (g == 0) std::snprintf(l1, sizeof l1, "0-1 Frames (>%.0fHz FP)", tps);
            else if (last) std::snprintf(l1, sizeof l1, "%g+ Frames (<%.0fHz FP)", lo, tps / lo);
            else std::snprintf(l1, sizeof l1, "%g-%g Frames (<%.0fHz FP)", lo, hi, tps / lo);
            if (last) std::snprintf(l2, sizeof l2, "(%.1fms+)", lo * msPer);
            else std::snprintf(l2, sizeof l2, "(%.1f-%.1fms)", lo * msPer, hi * msPer);
            auto col = bucketColor(g);
            for (char const* txt : {static_cast<char const*>(l1), static_cast<char const*>(l2)}) {
                auto lab = CCLabelBMFont::create(txt, "bigFont.fnt");
                lab->setAnchorPoint({1.f, 0.5f});
                lab->setScale(std::min(0.36f, (step + 1.f) / 32.f));
                lab->setColor(col);
                lab->setPosition({win.width - 10.f, y});
                card->addChild(lab);
                y -= step;
            }
        }
        scene->addChild(card, 10000);
        card->runAction(CCSequence::create(CCDelayTime::create(3.5f), CCFadeOut::create(0.6f),
                                           geode::cocos::CallFuncExt::create([] { counter::releaseCardHold(); }),
                                           CCRemoveSelf::create(), nullptr));
        return true;
    }

    // ---- left side bucket list, counting up one by one ----
    // one row per group: 0-1, 1-2, 2-3, 3-4, 4-5, 5-6, 6-8, 8-10, 10+
    constexpr int kRows = kBucketCount;
    CCNode* g_stats = nullptr;
    CCLabelBMFont* g_statNum[kRows] = {};
    CCLabelBMFont* g_statPct = nullptr;
    CCLabelBMFont* g_statAvg = nullptr;
    long long g_statKey = -1;

    void updateStats(PlayLayer* pl, bool show) {
        if (!show) {
            if (g_stats) { drop(g_stats); g_statKey = -1; }
            return;
        }
        bool counting = counter::isCounting();
        // what is shown depends only on this key, so the labels are only touched when it changes
        long long key = counting ? (1LL << 40) + counter::version()
                                 : (static_cast<long long>(counter::version()) << 20) + static_cast<long long>(counter::cueCursor());
        if (g_stats && key == g_statKey) return;
        g_statKey = key;

        if (!g_stats) {
            g_stats = newRoot(pl->m_uiLayer, 90);
            auto win = CCDirector::get()->getWinSize();
            float y = win.height - 14.f;
            for (int row = 0; row < kRows; ++row) {
                label(g_stats, bucketLabel(row), {6.f, y}, 0.4f, bucketColor(row), {0.f, 0.5f});
                g_statNum[row] = label(g_stats, "0", {108.f, y}, 0.4f, bucketColor(row), {1.f, 0.5f});
                y -= 16.f;
            }
            g_statPct = label(g_stats, "0.00%", {6.f, 26.f}, 0.4f, {255, 255, 255}, {0.f, 0.5f});
            g_statAvg = label(g_stats, "0.00", {6.f, 10.f}, 0.4f, {255, 255, 255}, {0.f, 0.5f});
        }

        int counts[kRows] = {};
        int total = 0, shown = 0;
        float sum = 0.f;
        auto add = [&](int w, float exact) {
            ++shown;
            sum += exact > 0.001f ? exact : static_cast<float>(w);    // the average with decimals when known
            ++counts[bucketOf(w, exact)];
        };
        for (auto& r : counter::results()) {
            // 25+ frame windows (free inputs) are left out completely, like the reference
            bool pressFree = r.counted && !counter::shownWindow(r.window());
            bool relFree = r.relCounted && !counter::shownWindow(r.relWindow());
            if (!pressFree) ++total;
            if (r.relFrame >= 0 && !relFree) ++total;
            if (counting) {                 // while counting: every window finished so far
                if (r.counted && !pressFree) add(r.window(), r.exactWindow());
                if (r.relCounted && r.relFrame >= 0 && !relFree) add(r.relWindow(), r.exactRelWindow());
            }
        }
        if (!counting) {                    // while playing: only what you have reached in this attempt
            auto& all = counter::cues();
            size_t n = std::min(counter::cueCursor(), all.size());
            for (size_t i = 0; i < n; ++i) add(all[i].window, all[i].exact);
        }

        char buf[48];
        for (int row = 0; row < kRows; ++row) g_statNum[row]->setString(std::to_string(counts[row]).c_str());
        std::snprintf(buf, sizeof buf, "%.2f%%", total ? 100.f * shown / total : 0.f);
        g_statPct->setString(buf);
        std::snprintf(buf, sizeof buf, "%.2f", shown ? sum / shown : 0.f);
        g_statAvg->setString(buf);
    }

    // ---- while counting: trial paths + status text ----
    CCDrawNode* g_lines = nullptr;     // finished trials, redrawn only when a trial finishes
    CCDrawNode* g_cur = nullptr;       // running trial, only the new segments are appended
    CCLabelBMFont* g_text = nullptr;
    int g_linesSerial = -1;
    size_t g_curDrawn = 0;
    std::string g_textStr;

    void updateCounting(PlayLayer* pl, bool on) {
        if (!on) {
            if (g_lines || g_cur || g_text) {
                CCNode* a = g_lines; drop(a); g_lines = nullptr;
                CCNode* b = g_cur; drop(b); g_cur = nullptr;
                CCNode* t = g_text; drop(t); g_text = nullptr;
                g_linesSerial = -1;
                g_curDrawn = 0;
                g_textStr.clear();
            }
            return;
        }
        if (!g_lines) {
            g_lines = kt::newDrawNode();
            pl->m_objectLayer->addChild(g_lines, 9997);
            g_cur = kt::newDrawNode();
            pl->m_objectLayer->addChild(g_cur, 9997);
            auto win = CCDirector::get()->getWinSize();
            g_text = CCLabelBMFont::create("", "bigFont.fnt");
            g_text->setScale(0.45f);
            g_text->setAlignment(kCCTextAlignmentCenter);
            g_text->setPosition({win.width / 2.f, 48.f});
            pl->m_uiLayer->addChild(g_text, 95);
            g_linesSerial = -1;
            g_curDrawn = 0;
            g_textStr.clear();
        }
        if (g_linesSerial != counter::trialSerial()) {
            g_linesSerial = counter::trialSerial();
            g_lines->clear();
            // only the runs that died are drawn (red). The white lines (runs that survived, the run going on
            // right now) are not drawn any more.
            ccColor4F red{1.f, 0.35f, 0.45f, 0.75f};
            for (auto& l : counter::trialLines()) {
                if (l.ok) continue;
                for (size_t i = 1; i < l.pts.size(); ++i) g_lines->drawSegment(l.pts[i - 1], l.pts[i], 0.8f, red);
            }
        }

        auto t = counter::countingText();
        if (t != g_textStr) {
            g_textStr = t;
            g_text->setString(t.c_str());
        }
    }
}

void reset() {
    // the nodes belong to the old level and die with it - just forget the pointers
    g_layer = nullptr;
    g_pathRoot = nullptr; g_pathCh.clear(); g_pathSize = 0;
    g_ringsRoot = nullptr; g_ringsCh.clear(); g_ringsShown = 0; g_ringsVersion = -1; g_countListVersion = -1;
    g_last = nullptr; g_lastShown = -2;
    g_stats = nullptr; g_statPct = g_statAvg = nullptr; g_statKey = -1;
    for (auto& l : g_statNum) l = nullptr;
    g_lines = g_cur = nullptr; g_text = nullptr; g_linesSerial = -1; g_curDrawn = 0; g_textStr.clear();
}

// Two switches:
//  - "Counter overlay" (Display tab): path, donut rings, numbers, the top right value, the counting text
//  - "Show Results List" (Window counter tab): the 0-1:, 2:, 3: ... list on the left
void update(PlayLayer* pl) {
    if (pl != g_layer) {
        reset();
        g_layer = pl;
    }
    // a window color was changed in the menu: rings, list and the top right value are drawn again
    static long long s_colors = 0;
    long long ck = colorKey();
    if (ck != s_colors) {
        s_colors = ck;
        if (g_ringsRoot) { drop(g_ringsRoot); g_ringsCh.clear(); g_ringsShown = 0; }
        if (g_stats) { drop(g_stats); g_statKey = -1; for (auto& l : g_statNum) l = nullptr; }
        g_lastShown = -2;
    }
    auto& c = Cfg::get();
    bool counting = counter::isCounting();
    updateCounting(pl, counting);       // the counting progress is always shown, whatever the overlay switch
    updatePath(pl, false);              // the white path line of the replay is not drawn any more
    updateRings(pl, c.counterOverlay);
    updateLast(pl, c.counterHud && !counting);     // "Window cue on screen" (Display tab)
    updateStats(pl, c.counterList);
}

// after a count: the title card, the level waits for it (see buildTitleCard)
bool showTitleCard(PlayLayer* pl) { return buildTitleCard(pl); }

} // namespace kt::view
