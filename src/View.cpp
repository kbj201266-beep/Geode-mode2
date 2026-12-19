// Window counter overlay (Antic's Counter / NaN Counter look):
//  - while counting: the paths of the trials (red = died), "Counting.. 10/26 / ETA ~51s", and a donut ring for
//    every press / release the moment its window is finished - one by one.
//  - while playing (yourself or the bot): the donut rings appear one by one as you reach each press / release.
//    Bottom right: the window of the last one in frames, ms and Hz (decimals as set in Counter Settings).
//  - "Show Results List": one row per band on the left ("0-1: 4", "1-2: 7" ...). It also counts up one by one.
// Colors, names, sounds and ranges come from the band list (Cfg::bands, the Bands button of the counter tab).
// Presses on the same frame (multi-press) get the label set for them ("2x" ...) above the ring.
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

    ccColor3B rgb(int v) {
        return {static_cast<GLubyte>((v >> 16) & 0xFF), static_cast<GLubyte>((v >> 8) & 0xFF),
                static_cast<GLubyte>(v & 0xFF)};
    }
    // the color of a window's band; a window in a gap of the band list gets the nearest band's color (before:
    // white - counted rings like 1.352 showed white when no switched-on band covered them). v2.0.3: with decimals
    // a gradient inside the band, towards the next band's color (Cfg::windowColor)
    ccColor3B colorFor(int w, double exact = -1.0) {
        return rgb(Cfg::get().windowColor(w, static_cast<float>(exact)));
    }
    // the window in frames (counted at the "Frames counted at" TPS) with the decimals set in Counter Settings;
    // whole frames stay a plain number
    // Always with the decimals set (3 -> "11.000", like NaN's counter). A window counted in whole frames only (CBF
    // Count off, or no decimals measured) gets a "~" behind it, like NaN's "11.000~": it is not measured between
    // frames.
    std::string windowText(int w, double exact, bool isFree = false) {
        auto& c = Cfg::get();
        if (isFree) return "25+";                        // free input (Count every click)
        if (exact > 0.001) return Cfg::num(c.framesOf(exact), c.decFrames);
        std::string s = Cfg::num(c.framesOf(static_cast<double>(w)), c.decFrames);
        if (c.decFrames > 0) s += "~";
        return s;
    }
    // the multi-press label of a press ("2x" ...), "" = none
    std::string multiText(counter::Cue const& c) {
        auto& cfg = Cfg::get();
        if (!cfg.multiOn || c.multi < 2) return "";
        return cfg.multiLabel(c.multi);
    }
    ccColor4F c4(ccColor3B c, float a = 1.f) { return {c.r / 255.f, c.g / 255.f, c.b / 255.f, a}; }

    // thick ring ("donut"). v2.0.3: a real circle - 64 filled pieces between the inner and the outer edge (before:
    // 20 short thick lines, the ring looked like a polygon with bumps where the lines met). Each piece is a little
    // wider than its share so neighbours overlap (no gaps); the colors are opaque, so the overlap does not show.
    void donut(CCDrawNode* n, CCPoint c, float r, float thick, ccColor4F col) {
        constexpr int seg = 64;
        float ri = std::max(0.f, r - thick / 2.f), ro = r + thick / 2.f;
        constexpr float kStep = 6.2831853f / seg;
        constexpr float kOver = kStep * 0.12f;
        for (int i = 0; i < seg; ++i) {
            float a0 = kStep * i - kOver, a1 = kStep * (i + 1) + kOver;
            float c0 = std::cos(a0), s0 = std::sin(a0), c1 = std::cos(a1), s1 = std::sin(a1);
            CCPoint q[4] = {CCPoint(c.x + ri * c0, c.y + ri * s0), CCPoint(c.x + ro * c0, c.y + ro * s0),
                            CCPoint(c.x + ro * c1, c.y + ro * s1), CCPoint(c.x + ri * c1, c.y + ri * s1)};
            // (a hair-thin edge of the same color: the piece is filled exactly to its corners - without an edge
            // the game's draw node shrinks the fill by half a unit and the pieces would show seams)
            n->drawPolygon(q, 4, col, 0.05f, col);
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
        if (c.pos.x < -1e8f) return;     // no position known (old replay): number only shows bottom right
        auto col = colorFor(c.window, c.exact);
        auto& chunk = g_ringsCh.at(g_ringsRoot, c.pos.x);
        float r = c.release ? 6.f : 9.f;
        float thick = c.release ? 2.6f : 3.6f;
        // black edge outside and inside the colored ring (like the reference): a wider black ring underneath
        donut(chunk.draw, c.pos, r, thick + 2.4f, {0.f, 0.f, 0.f, 1.f});
        donut(chunk.draw, c.pos, r, thick, c4(col, 1.f));
        label(chunk.node, windowText(c.window, c.exact, c.isFree), c.pos + ccp(-(r + 4.f), 0.f), c.release ? 0.3f : 0.4f, col,
              {1.f, 0.5f});
        // multi-press: its label above the ring
        auto m = multiText(c);
        if (!m.empty()) label(chunk.node, m, c.pos + ccp(0.f, r + 5.f), 0.34f, {255, 255, 255}, {0.5f, 0.f});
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

    // ---- bottom right: the last reached window, its length and the refresh rate (Hz) you need to hit it ----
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
        auto& cfg = Cfg::get();
        double tps = cfg.windowTps();      // the replay's TPS (its windows are in its ticks)
        // length in game ticks: with decimals when they were measured (CBF windows), else whole frames
        double len = c.exact > 0.001 ? c.exact : static_cast<double>(std::max(1, c.window));
        std::string text;
        auto m = multiText(c);
        if (!m.empty()) text += m + "\n";
        std::string num = windowText(c.window, c.exact, c.isFree);
        bool approx = !num.empty() && num.back() == '~';           // "11.000~" -> "11.000f~"
        if (approx) num.pop_back();
        text += (c.release ? "release " : "") + num + "f" + (approx ? "~" : "") + "\n";
        if (c.isFree) {
            // 25+ frames: a free input, any refresh rate hits it
            text += "free input";
        } else {
            text += Cfg::num(len * 1000.0 / tps, cfg.decMs) + " ms\n";
            text += Cfg::num(tps / len, cfg.decHz) + " Hz";
        }
        // how far the input may be early / late (only with decimals)
        if (c.exact > 0.001 && c.earlyEdge >= 0.0 && c.lateEdge >= 0.0 && cfg.decFrames > 0)
            text += "\n-" + Cfg::num(cfg.framesOf(c.earlyEdge), cfg.decFrames) + " / +" +
                    Cfg::num(cfg.framesOf(c.lateEdge), cfg.decFrames);
        g_last->setString(text.c_str());
        g_last->setColor(colorFor(c.window, c.exact));
    }

    // who made the level: RobTop for the main levels, YOUR name for a level of your own (editor), else its
    // creator ("" = unknown)
    std::string creatorOf(GJGameLevel* lvl) {
        if (!lvl) return "";
        if (lvl->m_levelType == GJLevelType::Main) return "RobTop";
        if (lvl->m_levelType == GJLevelType::Editor) return std::string(GameManager::sharedState()->m_playerName);
        return std::string(lvl->m_creatorName);
    }

    // ---- title card after a count (like NaN's CBF counter videos) ----
    // Black screen: the level's name on the left with its creator under it, the colorful legend of your bands
    // on the right ("4-5 Frames (<60Hz FP)" / "(16.7-20.8ms)"), biggest band at the top. A few seconds, then it
    // fades out - and only then the level starts (the counter holds the game until the card calls
    // releaseCardHold; the song is stopped meanwhile).
    bool buildTitleCard(PlayLayer* pl) {
        auto scene = CCDirector::get()->getRunningScene();
        if (!scene || !pl) return false;
        if (auto old = scene->getChildByID("kt-title-card")) old->removeFromParentAndCleanup(true);
        auto win = CCDirector::get()->getWinSize();
        auto card = CCLayerColor::create({0, 0, 0, 255});
        card->setID("kt-title-card");
        card->setCascadeOpacityEnabled(true);

        float maxW = win.width * 0.40f;
        std::string name = pl->m_level ? std::string(pl->m_level->m_levelName) : std::string();
        auto title = CCLabelBMFont::create(name.c_str(), "bigFont.fnt");
        title->setAnchorPoint({0.f, 0.5f});
        title->setPosition({win.width * 0.05f, win.height * 0.6f});
        title->setScale(std::min(1.1f, maxW / std::max(1.f, title->getContentSize().width)));
        card->addChild(title);

        // the creator under the name (your own name for your own level)
        std::string by = creatorOf(pl->m_level);
        if (!by.empty()) {
            auto sub = CCLabelBMFont::create(("by " + by).c_str(), "goldFont.fnt");
            sub->setAnchorPoint({0.f, 0.5f});
            sub->setScale(std::min(0.8f, maxW / std::max(1.f, sub->getContentSize().width)));
            float below = title->getContentSize().height * title->getScale() / 2.f + 14.f;
            sub->setPosition({win.width * 0.05f, title->getPositionY() - below});
            card->addChild(sub);
        }

        // legend: the switched-on bands, biggest at the top
        auto& cfg = Cfg::get();
        float base = cfg.frameBase();
        float msPer = 1000.f / base;
        std::vector<Band> list;
        for (auto& b : cfg.bands) if (b.on) list.push_back(b);
        std::stable_sort(list.begin(), list.end(), [](Band const& a, Band const& b) { return a.lo > b.lo; });
        int n = static_cast<int>(list.size());
        if (n > 0) {
            float step = (win.height - 24.f) / (n * 2);
            float y = win.height - 12.f - step / 2.f;
            for (auto& b : list) {
                bool open = b.top() >= 1000.f;          // "10+": no upper end
                std::string nm = b.label();
                char l1[128], l2[64];
                if (b.lo <= 0.f) std::snprintf(l1, sizeof l1, "%s Frames (>%.0fHz FP)", nm.c_str(), base / b.top());
                else std::snprintf(l1, sizeof l1, "%s Frames (<%.0fHz FP)", nm.c_str(), base / b.lo);
                if (open) std::snprintf(l2, sizeof l2, "(%.1fms+)", b.lo * msPer);
                else std::snprintf(l2, sizeof l2, "(%.1f-%.1fms)", b.lo * msPer, b.top() * msPer);
                auto col = rgb(b.color);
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
        }
        scene->addChild(card, 10000);
        card->runAction(CCSequence::create(CCDelayTime::create(3.5f), CCFadeOut::create(0.6f),
                                           geode::cocos::CallFuncExt::create([] { counter::releaseCardHold(); }),
                                           CCRemoveSelf::create(), nullptr));
        return true;
    }

    // ---- left side: one row per switched-on band, counting up one by one ----
    CCNode* g_stats = nullptr;
    std::vector<CCLabelBMFont*> g_statNum;     // the number of each row
    std::vector<int> g_statBand;               // the band of each row
    CCLabelBMFont* g_statPct = nullptr;
    CCLabelBMFont* g_statAvg = nullptr;
    long long g_statKey = -1;

    void updateStats(PlayLayer* pl, bool show) {
        if (!show) {
            if (g_stats) { drop(g_stats); g_statKey = -1; g_statNum.clear(); g_statBand.clear(); }
            return;
        }
        bool counting = counter::isCounting();
        // what is shown depends only on this key, so the labels are only touched when it changes
        long long key = counting ? (1LL << 40) + counter::version()
                                 : (static_cast<long long>(counter::version()) << 20) + static_cast<long long>(counter::cueCursor());
        if (g_stats && key == g_statKey) return;
        g_statKey = key;
        auto& cfg = Cfg::get();

        if (!g_stats) {
            g_stats = newRoot(pl->m_uiLayer, 90);
            g_statNum.clear();
            g_statBand.clear();
            auto win = CCDirector::get()->getWinSize();
            float y = win.height - 14.f;
            for (size_t i = 0; i < cfg.bands.size(); ++i) {
                auto& b = cfg.bands[i];
                if (!b.on) continue;
                if (y < 48.f) break;                     // no room for more rows above the % and the average
                auto col = rgb(b.color);
                label(g_stats, b.label() + ":", {6.f, y}, 0.4f, col, {0.f, 0.5f});
                g_statNum.push_back(label(g_stats, "0", {108.f, y}, 0.4f, col, {1.f, 0.5f}));
                g_statBand.push_back(static_cast<int>(i));
                y -= 16.f;
            }
            g_statPct = label(g_stats, "0.00%", {6.f, 26.f}, 0.4f, {255, 255, 255}, {0.f, 0.5f});
            g_statAvg = label(g_stats, "0.00", {6.f, 10.f}, 0.4f, {255, 255, 255}, {0.f, 0.5f});
        }

        std::vector<int> counts(cfg.bands.size(), 0);
        int total = 0, shown = 0, avgN = 0;
        double sum = 0.0;
        auto add = [&](int w, double exact, bool isFree) {
            ++shown;
            // the average in frames (with decimals when known); free inputs (25+) have no real size: left out
            if (!isFree) {
                sum += cfg.framesOf(exact > 0.001 ? exact : static_cast<double>(w));
                ++avgN;
            }
            int b = cfg.colorBandFor(w, static_cast<float>(exact));     // the same band as the ring's color

            if (b >= 0 && b < static_cast<int>(counts.size())) ++counts[b];
        };
        for (auto& r : counter::results()) {
            // 25+ frame windows (free inputs): counted with "Count every click", else left out like the reference
            bool pressFree = r.counted && !counter::listed(r.shown());
            bool relFree = r.relCounted && !counter::listed(r.relShown());
            if (!pressFree) ++total;
            if (r.relFrame >= 0 && !relFree) ++total;
            if (counting) {                 // while counting: every window finished so far
                if (r.counted && !pressFree)
                    add(r.window(), r.shown() ? counter::cbf(r.exactWindow()) : -1.0, !r.shown());
                if (r.relCounted && r.relFrame >= 0 && !relFree)
                    add(r.relWindow(), r.relShown() ? counter::cbf(r.exactRelWindow()) : -1.0, !r.relShown());
            }
        }
        if (!counting) {                    // while playing: only what you have reached in this attempt
            auto& all = counter::cues();
            size_t n = std::min(counter::cueCursor(), all.size());
            for (size_t i = 0; i < n; ++i) add(all[i].window, all[i].exact, all[i].isFree);
        }

        for (size_t row = 0; row < g_statNum.size() && row < g_statBand.size(); ++row) {
            int b = g_statBand[row];
            int v = b >= 0 && b < static_cast<int>(counts.size()) ? counts[b] : 0;
            g_statNum[row]->setString(std::to_string(v).c_str());
        }
        char buf[48];
        std::snprintf(buf, sizeof buf, "%.2f%%", total ? 100.f * shown / total : 0.f);
        g_statPct->setString(buf);
        g_statAvg->setString(Cfg::num(avgN ? sum / avgN : 0.0, std::max(cfg.decFrames, 1)).c_str());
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
            // right now) are not drawn any more. v2.0.3: pure, solid red (before a see-through pink-red that looked
            // orange on most backgrounds) and a little thicker
            ccColor4F red{1.f, 0.06f, 0.06f, 1.f};
            for (auto& l : counter::trialLines()) {
                if (l.ok) continue;
                for (size_t i = 1; i < l.pts.size(); ++i) g_lines->drawSegment(l.pts[i - 1], l.pts[i], 1.f, red);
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
    g_statNum.clear();
    g_statBand.clear();
    g_lines = g_cur = nullptr; g_text = nullptr; g_linesSerial = -1; g_curDrawn = 0; g_textStr.clear();
}

// Two switches:
//  - "Counter overlay" (Display tab): donut rings, numbers, the bottom right value, the counting text
//  - "Show Results List" (Window counter tab): the band list on the left
void update(PlayLayer* pl) {
    if (pl != g_layer) {
        reset();
        g_layer = pl;
    }
    // a band, the decimals or a label was changed in the menu: rings, list and the bottom right value are
    // drawn again
    static long long s_key = 0;
    long long key = Cfg::get().displayKey();
    if (key != s_key) {
        s_key = key;
        if (g_ringsRoot) { drop(g_ringsRoot); g_ringsCh.clear(); g_ringsShown = 0; }
        if (g_stats) { drop(g_stats); g_statKey = -1; g_statNum.clear(); g_statBand.clear(); }
        g_lastShown = -2;
    }
    auto& c = Cfg::get();
    bool counting = counter::isCounting();
    updateCounting(pl, counting);       // the counting progress is always shown, whatever the overlay switch
    updatePath(pl, false);              // the white path line of the replay is not drawn any more
    updateRings(pl, c.counterOverlay);
    updateLast(pl, c.counterHud && !counting);     // "Window + Hz (bottom right)" (Display tab)
    updateStats(pl, c.counterList);
}

// after a count: the title card, the level waits for it (see buildTitleCard)
bool showTitleCard(PlayLayer* pl) { return buildTitleCard(pl); }

} // namespace kt::view
