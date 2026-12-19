// Hitboxes, hitbox trail, and Hitborders (NaN style "accurate gaps").
//
// Hitboxes and trail LOOK like QOLMod's - written here from scratch, no QOLMod code is used (its author does
// not allow that). Thin 0.35 outlines drawn inside the box, hazards red, blocks blue, breakable / passable cyan,
// orbs / pads / portals / coins green, decoration-flagged objects none. The player red with a blue inner box
// (rotated box dark red, mini size followed), a trail of 480 ticks: outer boxes first, inner boxes on top, presses
// green / releases cyan, older boxes darker. Also drawn in the level editor (building and playtest).
//
// Hitborders: every object is grown by the player's size, so only the player's CENTER (yellow dot) matters:
//   red   = hazards grown by half the outer player box + solids grown by half the inner box  -> center in red = death
//   blue  = solids grown by half the outer player box                                         -> passable / landable
//   green = pads, orbs, portals grown by half the outer box
// All areas go into ONE grid: every cell gets exactly one color (red > green > blue), so areas never overlap
// and outlines are drawn only where the color changes.
//
// Performance: objects are sorted by x once per level, so each frame only the objects near the player are visited.
#include "Common.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>

using namespace geode::prelude;

namespace kt::hitbox {

namespace {
    constexpr float kInner = 0.3f;     // inner (solid-death) hitbox = 30% of the outer box
    constexpr float kMargin = 400.f;   // extra x range so wide objects are not missed
    struct TrailBox {
        CCRect outer, inner;
        uint8_t click;                 // 0 nothing, 1 a press started on this tick, 2 a release
        uint32_t seq = 0;              // running number (which boxes are already drawn)
    };
    std::deque<TrailBox> g_trail1, g_trail2;
    uint8_t g_pendingClick[2] = {0, 0};   // press / release that the next trail box of player 1 / 2 gets
    std::deque<CCPoint> g_center1, g_center2;
    std::deque<CCPoint> g_clicks;      // where the clicks / releases happened (dots on the yellow line)
    constexpr char const* kNodeId = "kt-hitbox-node";

    // Object hitboxes like QOLMod: hazards red, blocks / slopes blue, breakable and passable blocks cyan,
    // everything you interact with (orbs, pads, portals, speed changers, coins) green. Decoration, triggers,
    // collision blocks and other special objects have no hitbox drawn.
    enum class Kind { Skip, Hazard, Solid, Special, Passable };
    Kind kindOf(GameObject* o) {
        // decoration-flagged objects and triggers have no hitbox
        if (o->m_isTrigger || o->m_isDecoration || o->m_isDecoration2) return Kind::Skip;
        auto t = o->m_objectType;
        if (t == GameObjectType::Hazard || t == GameObjectType::AnimatedHazard) return Kind::Hazard;
        if (t == GameObjectType::Breakable || o->m_isPassable) return Kind::Passable;
        switch (t) {
            case GameObjectType::Solid:
            case GameObjectType::Slope: return Kind::Solid;
            case GameObjectType::Decoration:
            case GameObjectType::EnterEffectObject:
            case GameObjectType::CollisionObject:
            case GameObjectType::Special: return Kind::Skip;
            default: return Kind::Special;     // portals, pads, orbs, rings, speed changers, coins
        }
    }

    // In the editor (like the reference picture) triggers, start positions and other special objects get a green
    // box too. In a level they are invisible, so there they stay without one.
    Kind editorKind(GameObject* o) {
        auto k = kindOf(o);
        if (k != Kind::Skip) return k;
        auto t = o->m_objectType;
        if (o->m_isTrigger || o->m_objectID == 31 || t == GameObjectType::Modifier || t == GameObjectType::Special)
            return Kind::Special;
        return Kind::Skip;
    }

    // The player's real boxes. The outer one is exactly the box the game itself tests for collisions
    // (getObjectRect(): mini size, wave and every other mode included - before, the box was scaled by the
    // vehicle size once more, so a mini player's box came out too small). The inner one is 30% of it, centered.
    CCRect playerOuter(PlayerObject* p) { return p->getObjectRect(); }
    CCRect playerInner(PlayerObject* p) {
        CCRect o = playerOuter(p);
        float w = o.size.width * kInner, h = o.size.height * kInner;
        return {o.getMidX() - w / 2, o.getMidY() - h / 2, w, h};
    }

    // ticks kept in the trail: "Trail length" is set for 240 TPS. At a higher TPS the trail gets one box per
    // tick too (smoother), and keeps more of them, so it stays as long in time as at 240.
    // TPS has no upper limit: at a very high TPS not every tick is stored (at most kTrailStore boxes, spread over
    // the same time), so memory and drawing stay small. Press / release ticks are always stored.
    // v2.0.3: 24000 (before 4000) - 480 ticks of trail at 6000 TPS are 12000 boxes, every one of them is kept now
    // (before only every 3rd), so the trail really gets denser the higher the TPS.
    constexpr double kTrailStore = 24000.0;
    double trailWanted() {
        auto& c = Cfg::get();
        double k = std::max(1.0, static_cast<double>(c.currentTps()) / 240.0);
        if (!std::isfinite(k)) k = 1.0;
        return std::max(10.0, static_cast<double>(c.trailTicks) * k);
    }
    // store every n-th tick (1 up to 4000 kept ticks)
    int trailStride() { return static_cast<int>(std::ceil(std::min(trailWanted(), 1e12) / kTrailStore)); }
    int trailLimit() {
        return static_cast<int>(std::ceil(std::min(trailWanted(), 1e12) / trailStride()));
    }
    unsigned g_tickNo = 0;           // counts ticks for the stride

    // a trail box that can really be the player's box (no stale, empty or stretched box ever gets in)
    bool sanePlayerBox(CCRect const& r) {
        float v[4] = {r.origin.x, r.origin.y, r.size.width, r.size.height};
        for (float f : v) if (!std::isfinite(f)) return false;
        return r.size.width > 0.5f && r.size.height > 0.5f && r.size.width < 120.f && r.size.height < 120.f;
    }

    // ---- object cache: only hitbox objects, sorted by x ----
    GJBaseGameLayer* g_owner = nullptr;
    unsigned g_count = 0;
    std::vector<GameObject*> g_sorted;
    int g_sortTick = 0;

    // Moving objects (move triggers) change their x: the order is checked once a second. Every x is read ONCE
    // (before, the full sort asked every object for its x again in every comparison - on big levels a hitch
    // every second), and when nothing moved out of order (most levels) nothing is sorted at all.
    void resortByX() {
        static std::vector<std::pair<float, GameObject*>> keyed;
        keyed.clear();
        keyed.reserve(g_sorted.size());
        bool inOrder = true;
        float prev = -1e30f;
        for (auto o : g_sorted) {
            float x = o->getPositionX();
            if (x < prev) inOrder = false;
            prev = x;
            keyed.emplace_back(x, o);
        }
        if (inOrder) return;
        std::stable_sort(keyed.begin(), keyed.end(),
                         [](auto const& a, auto const& b) { return a.first < b.first; });
        for (size_t i = 0; i < keyed.size(); ++i) g_sorted[i] = keyed[i].second;
    }

    void ensureCache(GJBaseGameLayer* pl) {
        unsigned n = pl->m_objects ? pl->m_objects->count() : 0;
        if (pl == g_owner && n == g_count) {
            if (++g_sortTick % 60 == 0) resortByX();
            return;
        }
        g_owner = pl;
        g_count = n;
        g_sorted.clear();
        if (!pl->m_objects) return;
        g_sorted.reserve(n);
        for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (obj && kindOf(obj) != Kind::Skip) g_sorted.push_back(obj);
        }
        resortByX();
    }

    CCRect objRect(GameObject* o);

    // a box that can be drawn: real numbers, not empty, not absurdly big (scale 0, NaN or 10000-block-wide
    // objects exist in real levels and made the drawing code allocate huge buffers)
    bool validRect(CCRect const& r) {
        float v[4] = {r.origin.x, r.origin.y, r.size.width, r.size.height};
        for (float f : v) if (!std::isfinite(f)) return false;
        return r.size.width > 0.01f && r.size.height > 0.01f && r.size.width < 6000.f && r.size.height < 6000.f;
    }

    // objects the game currently ignores for collision: "no touch", or in a group that is toggled off
    bool collides(GameObject* o) { return !o->m_isNoTouch && !o->m_isGroupDisabled; }

    // only objects whose box really reaches into [x0, x1] (the visible part of the level)
    template <class F>
    void forNear(float x0, float x1, F&& f) {
        auto it = std::lower_bound(g_sorted.begin(), g_sorted.end(), x0 - kMargin,
                                   [](GameObject* o, float x) { return o->getPositionX() < x; });
        for (; it != g_sorted.end() && (*it)->getPositionX() <= x1 + kMargin; ++it) {
            if (!collides(*it)) continue;
            auto r = objRect(*it);
            if (!validRect(r)) continue;        // broken / invisible-size objects would poison the drawing
            if (r.getMaxX() < x0 || r.getMinX() > x1) continue;
            f(*it);
        }
    }

    // exactly the part of the level that is on screen (from the camera), so everything visible is drawn - also
    // when the camera is zoomed or moved by triggers
    void viewRange(GJBaseGameLayer* pl, float& x0, float& x1, float* y0 = nullptr, float* y1 = nullptr) {
        auto win = CCDirector::get()->getWinSize();
        if (auto layer = pl->m_objectLayer) {
            auto a = layer->convertToNodeSpace(CCPoint(0.f, 0.f));
            auto b = layer->convertToNodeSpace(CCPoint(win.width, win.height));
            x0 = std::min(a.x, b.x) - 40.f;
            x1 = std::max(a.x, b.x) + 40.f;
            if (y0) *y0 = std::min(a.y, b.y) - 40.f;
            if (y1) *y1 = std::max(a.y, b.y) + 40.f;
            if (std::isfinite(x0) && std::isfinite(x1) && x1 > x0 && x1 - x0 < 60000.f) return;
        }
        float px = pl->m_player1 ? pl->m_player1->getPositionX() : 0.f;
        x0 = px - win.width * 0.6f;
        x1 = px + win.width * 1.0f;
        if (y0) *y0 = -1e9f;
        if (y1) *y1 = 1e9f;
    }

    CCDrawNode* g_node = nullptr;     // kept as a pointer: no search through the level's children every frame
    CCDrawNode* getNode(PlayLayer* pl) {
        if (!g_node) {
            auto parent = pl->m_objectLayer;
            g_node = static_cast<CCDrawNode*>(parent->getChildByID(kNodeId));
            if (!g_node) {
                g_node = kt::newDrawNode();
                g_node->setID(kNodeId);
                parent->addChild(g_node, 9999);
            }
        }
        return g_node;
    }

    // QOLMod style: thin outline (Line width, 0.35 by default), filled only when "Fill hitboxes" is on.
    // Takes plain points (no list made per box: hundreds of boxes are drawn every frame).
    void polyN(CCDrawNode* n, CCPoint const* v, unsigned count, ccColor3B c, bool fill, float alpha = 1.f) {
        if (count < 3) return;
        auto& cfg = Cfg::get();
        ccColor4F border{c.r / 255.f, c.g / 255.f, c.b / 255.f, alpha};
        bool doFill = fill || cfg.hitboxFill;
        ccColor4F fillC{border.r, border.g, border.b, doFill ? std::clamp(cfg.boxFillAlpha, 0.f, 1.f) * alpha : 0.f};
        n->drawPolygon(const_cast<CCPoint*>(v), count, fillC, std::clamp(cfg.hitLine, 0.05f, 4.f), border);
    }
    void poly(CCDrawNode* n, std::vector<CCPoint> const& v, ccColor3B c, bool fill, float alpha = 1.f) {
        polyN(n, v.data(), static_cast<unsigned>(v.size()), c, fill, alpha);
    }
    // the 4 corners of a box with the outline drawn INSIDE it, into out[4]
    void rectIn(CCRect const& r, float w, CCPoint* out) {
        float ix = std::min(w, r.size.width / 4.f), iy = std::min(w, r.size.height / 4.f);
        float x0 = r.origin.x + ix, y0 = r.origin.y + iy, x1 = r.getMaxX() - ix, y1 = r.getMaxY() - iy;
        out[0] = CCPoint(x0, y0);
        out[1] = CCPoint(x1, y0);
        out[2] = CCPoint(x1, y1);
        out[3] = CCPoint(x0, y1);
    }

    std::vector<CCPoint> corners(CCRect const& r) {
        return {{r.getMinX(), r.getMinY()}, {r.getMaxX(), r.getMinY()}, {r.getMaxX(), r.getMaxY()}, {r.getMinX(), r.getMaxY()}};
    }
    float lineW() { return std::clamp(Cfg::get().hitLine, 0.05f, 4.f); }

    CCRect innerOf(CCRect const& outer) {
        float w = outer.size.width * kInner, h = outer.size.height * kInner;
        return {outer.getMidX() - w / 2, outer.getMidY() - h / 2, w, h};
    }

    // axis aligned box of an object (rotated objects use the box around their corners)
    CCRect objRect(GameObject* o) {
        if (o->m_orientedBox) {
            auto& c = o->m_orientedBox->m_corners;
            float x0 = c[0].x, x1 = c[0].x, y0 = c[0].y, y1 = c[0].y;
            for (auto& p : c) {
                x0 = std::min(x0, p.x); x1 = std::max(x1, p.x);
                y0 = std::min(y0, p.y); y1 = std::max(y1, p.y);
            }
            return {x0, y0, x1 - x0, y1 - y0};
        }
        return o->getObjectRect();
    }

    CCRect grow(CCRect const& r, float hx, float hy) {
        return {r.origin.x - hx, r.origin.y - hy, r.size.width + 2 * hx, r.size.height + 2 * hy};
    }

    // rotated by something that is not a multiple of 90 degrees (then its box is not axis aligned)
    bool isTilted(GameObject* o) {
        if (!o->m_orientedBox) return false;
        float r = std::fmod(std::fabs(o->getRotation()), 90.f);
        return r > 0.5f && r < 89.5f;
    }

    // saw blades and other round hazards: the game tests a circle, not a box
    bool isCircle(GameObject* o) {
        // only round hazards (saws): orbs, pads and portals get a box (like the reference picture)
        auto t = o->m_objectType;
        if (t != GameObjectType::Hazard && t != GameObjectType::AnimatedHazard) return false;
        float r = o->m_objectRadius;
        return std::isfinite(r) && r > 0.f && r < 2000.f;
    }

    bool needsPolygon(GameObject* o) {
        return o->m_objectType == GameObjectType::Slope || isTilted(o) || isCircle(o);
    }

    // The real hitbox shape: a circle for round hazards, a triangle for slopes (45 and 22.5 degree), the rotated
    // box for tilted objects, otherwise the plain rectangle.
    std::vector<CCPoint> shapeOf(GameObject* o) {
        if (isCircle(o)) {
            auto r = objRect(o);
            CCPoint c(r.getMidX(), r.getMidY());
            float rad = o->m_objectRadius * std::max(std::fabs(o->getScaleX()), std::fabs(o->getScaleY()));
            std::vector<CCPoint> pts;
            // as many corners as the circle's size needs to look round (before: always 120 - a screen full of
            // saws was thousands of points every frame, and each hitborder hull sorted 480 of them)
            int seg = std::clamp(static_cast<int>(rad * 0.8f), 24, 72);
            pts.reserve(static_cast<size_t>(seg));
            for (int i = 0; i < seg; ++i) {
                float a = 6.2831853f * i / seg;
                pts.push_back(CCPoint(c.x + rad * std::cos(a), c.y + rad * std::sin(a)));
            }
            return pts;
        }
        if (o->m_objectType == GameObjectType::Slope) {
            auto r = objRect(o);
            CCPoint bl(r.getMinX(), r.getMinY()), br(r.getMaxX(), r.getMinY());
            CCPoint tl(r.getMinX(), r.getMaxY()), tr(r.getMaxX(), r.getMaxY());
#ifdef GEODE_IS_WINDOWS
            // slopeFloorTop / slopeWallLeft do not exist on Windows (inlined by the compiler), so the triangle is
            // computed from the object itself: the unrotated slope is the right triangle bl, br, tr (ramp going up
            // to the right, vertical wall on the right); flip and rotation are applied to it and every point is
            // snapped to the corner of the box it lands in.
            float a = o->getRotation() * 3.14159265f / 180.f;
            float ca = std::cos(a), sa = std::sin(a);
            std::vector<CCPoint> tri;
            for (CCPoint p : {CCPoint(-1.f, -1.f), CCPoint(1.f, -1.f), CCPoint(1.f, 1.f)}) {
                if (o->m_isFlipX) p.x = -p.x;
                if (o->m_isFlipY) p.y = -p.y;
                float x = p.x * ca + p.y * sa;          // cocos rotation is clockwise
                float y = -p.x * sa + p.y * ca;
                tri.push_back(CCPoint(x < 0.f ? r.getMinX() : r.getMaxX(), y < 0.f ? r.getMinY() : r.getMaxY()));
            }
            return tri;
#else
            // GD's names describe the FLAT sides of the triangle: slopeFloorTop = the flat (floor) side is at the
            // top (an upside-down slope), slopeWallLeft = the vertical wall is on the left.
            bool flatTop = o->slopeFloorTop();
            bool wallLeft = o->slopeWallLeft();
            if (flatTop) return wallLeft ? std::vector<CCPoint>{tl, tr, bl} : std::vector<CCPoint>{tl, tr, br};
            return wallLeft ? std::vector<CCPoint>{bl, br, tl} : std::vector<CCPoint>{bl, br, tr};
#endif
        }
        if (isTilted(o)) {
            auto& c = o->m_orientedBox->m_corners;
            return std::vector<CCPoint>(c.begin(), c.end());
        }
        return corners(o->getObjectRect());
    }

    std::vector<CCPoint> hullOf(std::vector<CCPoint> pts);

    // shape grown by a box of half size (hx, hy) = convex hull of the shape moved to every box corner
    std::vector<CCPoint> grownHull(std::vector<CCPoint> const& shape, float hx, float hy) {
        std::vector<CCPoint> pts;
        for (auto& p : shape) {
            pts.push_back(CCPoint(p.x - hx, p.y - hy));
            pts.push_back(CCPoint(p.x + hx, p.y - hy));
            pts.push_back(CCPoint(p.x + hx, p.y + hy));
            pts.push_back(CCPoint(p.x - hx, p.y + hy));
        }
        return hullOf(std::move(pts));
    }

    // convex hull (monotone chain)
    std::vector<CCPoint> hullOf(std::vector<CCPoint> pts) {
        if (pts.size() < 3) return pts;
        std::sort(pts.begin(), pts.end(), [](CCPoint const& a, CCPoint const& b) {
            return a.x < b.x || (a.x == b.x && a.y < b.y);
        });
        auto cross = [](CCPoint const& o, CCPoint const& a, CCPoint const& b) {
            return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
        };
        std::vector<CCPoint> h(pts.size() * 2);
        size_t k = 0;
        for (size_t i = 0; i < pts.size(); ++i) {
            while (k >= 2 && cross(h[k - 2], h[k - 1], pts[i]) <= 0) --k;
            h[k++] = pts[i];
        }
        for (size_t i = pts.size() - 1, t = k + 1; i > 0; --i) {
            while (k >= t && cross(h[k - 2], h[k - 1], pts[i - 1]) <= 0) --k;
            h[k++] = pts[i - 1];
        }
        h.resize(k > 0 ? k - 1 : 0);
        return h;
    }

    void fillPoly(CCDrawNode* n, std::vector<CCPoint> const& v, ccColor4F fill, float bw, ccColor4F border) {
        if (v.size() < 3) return;
        n->drawPolygon(const_cast<CCPoint*>(v.data()), static_cast<unsigned>(v.size()), fill, bw, border);
    }

    struct Area {
        CCRect r;
        uint8_t level;      // 1 blue, 2 green, 3 red (higher wins)
    };

    // NaN GD hitborder colors: dark red death area (almost opaque) with a bright red edge, solid blue landing
    // area, see-through green for orbs / pads / portals with a bright green edge
    const ccColor4F kRedFill{0.55f, 0.f, 0.f, 0.9f};
    const ccColor4F kRedLine{1.f, 0.04f, 0.04f, 1.f};
    const ccColor4F kBlueFill{0.04f, 0.1f, 1.f, 1.f};
    const ccColor4F kGreenFill{0.05f, 0.85f, 0.1f, 0.45f};
    const ccColor4F kGreenLine{0.25f, 1.f, 0.25f, 1.f};
    // wave (NaN's wave view): every block is deadly - see-through red, so the blocks still show through, with
    // a bright red edge
    const ccColor4F kWaveRedFill{0.78f, 0.04f, 0.06f, 0.55f};

    // One grid for all areas: every cell gets the highest level that covers it.
    void drawAreas(CCDrawNode* n, std::vector<Area> const& areas, float bw, float fillA,
                   ccColor4F redFill = kRedFill) {
        if (areas.empty()) return;
        // the work lists are kept from frame to frame (no new memory every frame)
        static std::vector<float> xs, ys;
        xs.clear();
        ys.clear();
        xs.reserve(areas.size() * 2);
        ys.reserve(areas.size() * 2);
        for (auto& a : areas) {
            xs.push_back(a.r.getMinX()); xs.push_back(a.r.getMaxX());
            ys.push_back(a.r.getMinY()); ys.push_back(a.r.getMaxY());
        }
        auto same = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
        std::sort(xs.begin(), xs.end());
        std::sort(ys.begin(), ys.end());
        xs.erase(std::unique(xs.begin(), xs.end(), same), xs.end());
        ys.erase(std::unique(ys.begin(), ys.end(), same), ys.end());
        int nx = static_cast<int>(xs.size()) - 1, ny = static_cast<int>(ys.size()) - 1;
        if (nx <= 0 || ny <= 0) return;

        (void)fillA;
        ccColor4F plain[4] = {{0, 0, 0, 0}, kBlueFill, kGreenFill, redFill};
        // Very busy screens would need a gigantic grid (cells = columns x rows): that ran out of memory and
        // crashed. Then every area is simply drawn on its own, blue first, red last (red still on top).
        if (static_cast<size_t>(nx) * static_cast<size_t>(ny) > 250000) {
            for (uint8_t lvl = 1; lvl <= 3; ++lvl) {
                for (auto& a : areas) {
                    if (a.level != lvl) continue;
                    auto q = corners(a.r);
                    n->drawPolygon(q.data(), 4, plain[lvl], lvl >= 2 ? bw / 2.f : 0.f,
                                   lvl == 3 ? kRedLine : lvl == 2 ? kGreenLine : plain[1]);
                }
            }
            return;
        }

        auto idx = [](std::vector<float> const& v, float x) {
            return static_cast<int>(std::lower_bound(v.begin(), v.end(), x - 0.005f) - v.begin());
        };
        static std::vector<uint8_t> cell;
        cell.assign(static_cast<size_t>(nx) * ny, 0);
        auto at = [&](int i, int j) -> uint8_t& { return cell[static_cast<size_t>(j) * nx + i]; };
        for (auto& a : areas) {
            int x0 = idx(xs, a.r.getMinX()), x1 = idx(xs, a.r.getMaxX());
            int y0 = idx(ys, a.r.getMinY()), y1 = idx(ys, a.r.getMaxY());
            for (int j = y0; j < y1 && j < ny; ++j)
                for (int i = x0; i < x1 && i < nx; ++i) at(i, j) = std::max(at(i, j), a.level);
        }

        ccColor4F fills[4] = {{0, 0, 0, 0}, kBlueFill, kGreenFill, redFill};
        ccColor4F borders[4] = {{0, 0, 0, 0}, {0, 0, 0, 0}, kGreenLine, kRedLine};

        // fill: cells become as few rectangles as possible (a row run is stacked onto the run above it when
        // both have the same x range and color), so no two quads share an edge or overlap.
        struct Open { int s, e, j0; uint8_t v; };
        static std::vector<Open> open, next;
        open.clear();
        auto flush = [&](Open const& o, int jEnd) {
            CCPoint q[4] = {{xs[o.s], ys[o.j0]}, {xs[o.e], ys[o.j0]}, {xs[o.e], ys[jEnd]}, {xs[o.s], ys[jEnd]}};
            n->drawPolygon(q, 4, fills[o.v], 0.f, fills[o.v]);
        };
        for (int j = 0; j < ny; ++j) {
            next.clear();
            int i = 0;
            while (i < nx) {
                uint8_t v = at(i, j);
                int s = i;
                while (i < nx && at(i, j) == v) ++i;
                if (!v) continue;
                Open cur{s, i, j, v};
                for (auto& o : open) {
                    if (o.j0 >= 0 && o.s == s && o.e == i && o.v == v) { cur.j0 = o.j0; o.j0 = -1; break; }
                }
                next.push_back(cur);
            }
            for (auto& o : open) if (o.j0 >= 0) flush(o, j);
            open.swap(next);
        }
        for (auto& o : open) flush(o, ny);

        // outline: drawn where the color changes, in the color of the higher area (blue has none).
        // Neighbouring edge pieces of the same color are joined into one long line, so even a big level only
        // needs a few lines instead of one per cell.
        if (bw <= 0.f) return;
        float rad = bw / 2.f;
        auto val = [&](int i, int j) -> uint8_t { return (i < 0 || j < 0 || i >= nx || j >= ny) ? 0 : at(i, j); };
        auto edge = [](uint8_t a, uint8_t b) -> uint8_t {
            uint8_t hi = std::max(a, b);
            return (hi >= 2 && a != b) ? hi : 0;
        };
        // vertical lines at every x boundary
        for (int i = 0; i <= nx; ++i) {
            int j = 0;
            while (j < ny) {
                uint8_t e = edge(val(i - 1, j), val(i, j));
                if (!e) { ++j; continue; }
                int s = j;
                while (j < ny && edge(val(i - 1, j), val(i, j)) == e) ++j;
                n->drawSegment({xs[i], ys[s]}, {xs[i], ys[j]}, rad, borders[e]);
            }
        }
        // horizontal lines at every y boundary
        for (int j = 0; j <= ny; ++j) {
            int i = 0;
            while (i < nx) {
                uint8_t e = edge(val(i, j - 1), val(i, j));
                if (!e) { ++i; continue; }
                int s = i;
                while (i < nx && edge(val(i, j - 1), val(i, j)) == e) ++i;
                n->drawSegment({xs[s], ys[j]}, {xs[i], ys[j]}, rad, borders[e]);
            }
        }
    }

    void pushCenter(std::deque<CCPoint>& t, PlayerObject* p) {
        if (!p) return;
        t.push_back(p->getPosition());
        int limit = trailLimit();
        while (static_cast<int>(t.size()) > limit) t.pop_front();
    }

    void drawCenter(CCDrawNode* n, std::deque<CCPoint> const& t, PlayerObject* p, ccColor4F col) {
        // one point per tick: at a high TPS most of them are less than half a unit apart - only every point that
        // moved at least 0.5 from the last drawn one becomes a segment (same line, far fewer segments, no lag)
        if (!t.empty()) {
            CCPoint last = t.front();
            for (size_t i = 1; i < t.size(); ++i) {
                bool end = i + 1 == t.size();
                if (!end && std::fabs(t[i].x - last.x) < 0.5f && std::fabs(t[i].y - last.y) < 0.5f) continue;
                n->drawSegment(last, t[i], 0.6f, col);
                last = t[i];
            }
        }
        if (!p) return;
        auto c = p->getPosition();
        CCPoint dot[4] = {{c.x - 2.5f, c.y - 2.5f}, {c.x + 2.5f, c.y - 2.5f}, {c.x + 2.5f, c.y + 2.5f}, {c.x - 2.5f, c.y + 2.5f}};
        n->drawPolygon(dot, 4, col, 0.f, col);
    }

    void drawHitborders(CCDrawNode* n, PlayLayer* pl) {
        auto outer = playerOuter(pl->m_player1);      // follows mini size
        auto inner = playerInner(pl->m_player1);
        float ox = outer.size.width / 2, oy = outer.size.height / 2;
        float ix = inner.size.width / 2, iy = inner.size.height / 2;
        // Wave (like NaN's wave view): the wave dies on every block and slope, so they are red death areas too
        // (grown by the wave's box), see-through so the level shows through, and the center line is white with a
        // ring at every click. Passable blocks stay as they are.
        bool wave = pl->m_player1->m_isDart;
        ccColor4F redFill = wave ? kWaveRedFill : kRedFill;

        // Straight boxes go into the merged grid. Slopes and tilted objects are not rectangles, so they get
        // their exact grown shape as a polygon instead (blue ones under the grid, red/green ones on top).
        static std::vector<Area> areas;                  // kept from frame to frame (no new memory per frame)
        static std::vector<std::vector<CCPoint>> blueP, greenP, redP;
        areas.clear();
        blueP.clear();
        greenP.clear();
        redP.clear();
        float x0, x1;
        viewRange(pl, x0, x1);
        forNear(x0, x1, [&](GameObject* obj) {
            auto kind = kindOf(obj);
            bool passable = kind == Kind::Passable;
            if (passable) kind = Kind::Solid;      // landable like a block (no core if passable)
            if (kind == Kind::Solid && obj->m_objectType == GameObjectType::Slope && obj->m_slopeIsHazard) kind = Kind::Hazard;
            if (wave && kind == Kind::Solid && !passable) kind = Kind::Hazard;     // wave: every block kills
            if (needsPolygon(obj)) {
                auto shape = shapeOf(obj);
                switch (kind) {
                    case Kind::Hazard: redP.push_back(grownHull(shape, ox, oy)); break;
                    case Kind::Solid:
                        blueP.push_back(grownHull(shape, ox, oy));
                        // 45 / 22.5 degree slopes have no red core (like NaN's hitborders); rotated blocks do
                        if (!obj->m_isPassable && obj->m_objectType != GameObjectType::Slope)
                            redP.push_back(grownHull(shape, ix, iy));
                        break;
                    case Kind::Special: greenP.push_back(grownHull(shape, ox, oy)); break;
                    default: break;
                }
                return;
            }
            auto r = objRect(obj);
            switch (kind) {
                case Kind::Hazard: areas.push_back({grow(r, ox, oy), 3}); break;
                case Kind::Solid:
                    areas.push_back({grow(r, ox, oy), 1});
                    // passable blocks (jump through from below) can never kill: no red core
                    if (!obj->m_isPassable) areas.push_back({grow(r, ix, iy), 3});
                    break;
                case Kind::Special: areas.push_back({grow(r, ox, oy), 2}); break;
                default: break;
            }
        });

        float bw = Cfg::get().hitBorder;
        for (auto& p : blueP) fillPoly(n, p, kBlueFill, 0.f, kBlueFill);
        drawAreas(n, areas, bw, 1.f, redFill);
        for (auto& p : greenP) fillPoly(n, p, kGreenFill, bw / 2.f, kGreenLine);
        for (auto& p : redP) fillPoly(n, p, redFill, bw / 2.f, kRedLine);

        // the center line (yellow, white in the wave) gets its points per physics tick (onTick), so it always
        // follows the player
        ccColor4F lineCol = wave ? ccColor4F{1.f, 1.f, 1.f, 1.f} : ccColor4F{1.f, 0.95f, 0.1f, 1.f};
        // v2.0.3: while the window counter counts, the line is red (not yellow / orange): it shows the test runs
        if (counter::isCounting()) lineCol = ccColor4F{1.f, 0.06f, 0.06f, 1.f};
        if (g_center1.empty()) pushCenter(g_center1, pl->m_player1);
        drawCenter(n, g_center1, pl->m_player1, lineCol);
        if (pl->m_gameState.m_isDualMode) {
            if (g_center2.empty()) pushCenter(g_center2, pl->m_player2);
            drawCenter(n, g_center2, pl->m_player2, lineCol);
        }
        // at every click and release a dot on the line (like NaN's) - in the wave a small white ring
        for (auto& c : g_clicks) {
            constexpr int seg = 12;
            CCPoint pts[seg];
            float r = wave ? 3.4f : 2.6f;
            for (int i = 0; i < seg; ++i) {
                float a = 6.2831853f * i / seg;
                pts[i] = CCPoint(c.x + r * std::cos(a), c.y + r * std::sin(a));
            }
            if (wave) n->drawPolygon(pts, seg, ccColor4F{0.f, 0.f, 0.f, 0.f}, 0.7f, lineCol);
            else n->drawPolygon(pts, seg, lineCol, 0.f, lineCol);
        }
    }

    // the hitbox colors of QOLMod (same as the game's own debug draw)
    const ccColor3B kHazardCol{255, 0, 0};       // spikes, saws
    const ccColor3B kSolidCol{0, 0, 255};        // blocks, slopes, the player's inner box
    const ccColor3B kPassCol{0, 255, 255};       // breakable / passable blocks
    const ccColor3B kOtherCol{0, 255, 0};        // orbs, pads, portals, coins
    const ccColor3B kPlayerCol{255, 0, 0};       // the player's box
    const ccColor3B kPlayerRotCol{170, 0, 0};    // the player's rotated box
    ccColor4F c4f(ccColor3B c, float a) { return {c.r / 255.f, c.g / 255.f, c.b / 255.f, a}; }

    void drawObject(CCDrawNode* n, GameObject* o, float alpha, Kind kind) {
        ccColor3B col;
        switch (kind) {
            case Kind::Hazard: col = kHazardCol; break;
            case Kind::Solid: col = kSolidCol; break;
            case Kind::Passable: col = kPassCol; break;
            case Kind::Skip: return;
            default: col = kOtherCol; break;
        }
        // Circles for round hazards, triangles for slopes, oriented boxes for rotated objects, else a rect.
        if (isCircle(o)) {
            poly(n, shapeOf(o), col, false, alpha);
        } else if (o->m_objectType == GameObjectType::Slope) {
            auto tri = shapeOf(o);
            if (!o->m_slopeIsHazard) {
                poly(n, tri, col, false, alpha);
                return;
            }
            // spike slope: the triangle in its block color, the deadly slanted side in red on top
            poly(n, tri, col, false, alpha);
            for (size_t i = 0; i < tri.size(); ++i) {
                auto& a = tri[i];
                auto& b = tri[(i + 1) % tri.size()];
                if (std::fabs(a.x - b.x) > 0.5f && std::fabs(a.y - b.y) > 0.5f)
                    n->drawSegment(a, b, std::clamp(Cfg::get().hitLine, 0.05f, 4.f), c4f(kHazardCol, alpha));
            }
        } else if (o->m_orientedBox) {
            auto& c = o->m_orientedBox->m_corners;   // std::array<CCPoint, 4> in 2.2091
            CCPoint q[4] = {c[0], c[1], c[2], c[3]};
            polyN(n, q, 4, col, false, alpha);
        } else {
            CCPoint q[4];
            rectIn(o->getObjectRect(), lineW(), q);
            polyN(n, q, 4, col, false, alpha);
        }
    }

    // Player like QOLMod: the rotated box (if the player has one) in dark red, the box in red, the inner box
    // (30%) in blue - thin outlines, filled only with "Fill hitboxes".
    void drawPlayer(CCDrawNode* n, PlayerObject* p, float alpha) {
        if (!p) return;
        if (p->m_orientedBox) {
            auto& c = p->m_orientedBox->m_corners;
            CCPoint q[4] = {c[0], c[1], c[2], c[3]};
            polyN(n, q, 4, kPlayerRotCol, false, alpha);
        }
        CCPoint q[4];
        rectIn(playerOuter(p), lineW(), q);
        polyN(n, q, 4, kPlayerCol, false, alpha);
        rectIn(playerInner(p), lineW(), q);
        polyN(n, q, 4, kSolidCol, false, alpha);
    }

    // ---- hitbox trail ----
    // Trail = the player hitbox of every physics tick as hollow outlines: the box red (a press tick green, a
    // release tick cyan) and the inner 30% box blue, filled only when "Fill hitboxes" is on. The dark red rotated
    // box belongs to the player only (Player hitbox), it is not left in the trail. Older parts get darker (8 steps,
    // up to 0.75 taken off each color channel at the end of a full trail). It follows the TPS: at 240 TPS the
    // single boxes show, the higher the TPS the closer they lie.
    //
    // Drawing (v1.10.8): every box is drawn ONCE. Before, the whole trail was drawn again every frame - at a high
    // TPS up to 1800 outlined boxes per frame, which lagged badly. Now:
    //  - drawn boxes stay in small chunks (two draw nodes each: the boxes, and the inner boxes which always lie
    //    above every box); each frame only the boxes added since the last frame are drawn into the newest chunk
    //  - a chunk is removed as a whole once all its boxes are older than the trail length
    //  - a chunk is drawn again only when it gets one step darker or a look setting (opacity, line width, fill)
    //    changes - a few chunks per second instead of the whole trail every frame
    //  - chunks outside the screen are not rendered at all
    //  - a box that lies less than kTrailGap from the last drawn box is not drawn (it would not change the
    //    picture)
    // v2.0.3: kTrailGap 0.02 (before 0.75). At 240 TPS the player moves about 1.3 units per tick, at 480 about 0.65,
    // at 6000 about 0.05 - with 0.75 every 2nd box was left out at 480 and almost all of them at 6000, so the trail
    // looked the same at every TPS. Now only boxes on (nearly) the same spot are left out: 480 TPS shows twice the
    // boxes of 240, 6000 TPS 25 times as many. Chunks hold more boxes at a high TPS (fewer nodes, see chunkBoxes).
    constexpr size_t kChunkBoxes = 40;
    constexpr int kShades = 8;
    constexpr float kTrailGap = 0.02f;
    size_t chunkBoxes() {
        double k = static_cast<double>(Cfg::get().currentTps()) / 240.0;
        if (!std::isfinite(k)) k = 1.0;
        return static_cast<size_t>(std::clamp(static_cast<double>(kChunkBoxes) * k, static_cast<double>(kChunkBoxes), 320.0));
    }

    struct TrailChunk {
        CCDrawNode* outer = nullptr;     // the boxes (red / green / cyan)
        CCDrawNode* inner = nullptr;     // the inner boxes (blue)
        std::vector<TrailBox> boxes;
        uint32_t lastSeq = 0;
        int shade = 0;                   // darkness step it is drawn with
        float minX = 1e9f, maxX = -1e9f;
    };
    struct TrailDraw {
        std::deque<TrailChunk> chunks;
        uint32_t handled = 0;            // the newest box already looked at (drawn or left out)
        bool hasLast = false;
        TrailBox last{};                 // the last box that was drawn
    };
    TrailDraw g_draw[2];
    CCNode* g_trailParent = nullptr;     // the hitbox draw node the chunks live in
    CCNode* g_outerRoot = nullptr;       // all boxes
    CCNode* g_innerRoot = nullptr;       // all inner boxes (above every box)
    bool g_trailDropPending = false;     // a reset happened: the drawn chunks go at the next frame
    long long g_trailLook = 0;           // the look settings the chunks were drawn with
    uint32_t g_seq = 0;

    // the chunks belong to a level / editor that may already be gone: forget them without touching them
    void forgetTrailNodes() {
        for (auto& d : g_draw) {
            d.chunks.clear();
            d.handled = 0;
            d.hasLast = false;
        }
        g_trailParent = g_outerRoot = g_innerRoot = nullptr;
        g_trailDropPending = false;
    }
    void removeChunk(TrailChunk& ch) {
        if (ch.outer) ch.outer->removeFromParentAndCleanup(true);
        if (ch.inner) ch.inner->removeFromParentAndCleanup(true);
        ch.outer = ch.inner = nullptr;
    }
    // only while the node they live in is known to be alive
    void removeTrailChunks() {
        for (auto& d : g_draw) {
            for (auto& ch : d.chunks) removeChunk(ch);
            d.chunks.clear();
            d.hasLast = false;
        }
    }

    long long trailLookKey() {
        auto& c = Cfg::get();
        auto q = [](float v) { return static_cast<long long>(std::lround(v * 1000.f)); };
        return q(c.trailAlpha) + q(c.boxFillAlpha) * 2003LL + q(c.hitLine) * 4006009LL + (c.hitboxFill ? 1LL << 40 : 0LL);
    }

    // the corners of a box with the outline drawn INSIDE it (so the drawn box is exactly the hitbox)
    void insetCorners(CCRect const& r, float w, CCPoint* out) {
        float ix = std::min(w, r.size.width / 4.f), iy = std::min(w, r.size.height / 4.f);
        float x0 = r.origin.x + ix, y0 = r.origin.y + iy, x1 = r.getMaxX() - ix, y1 = r.getMaxY() - iy;
        out[0] = CCPoint(x0, y0);
        out[1] = CCPoint(x1, y0);
        out[2] = CCPoint(x1, y1);
        out[3] = CCPoint(x0, y1);
    }

    float shadeDark(int s) { return 0.75f * (static_cast<float>(s) + 0.5f) / static_cast<float>(kShades); }

    void drawChunkBox(TrailChunk& ch, TrailBox const& b, float dark) {
        auto& cfg = Cfg::get();
        float a = std::clamp(cfg.trailAlpha, 0.05f, 1.f);            // "Trail opacity" slider
        float fillA = cfg.hitboxFill ? std::clamp(cfg.boxFillAlpha, 0.f, 1.f) * a : 0.f;
        float bw = lineW();
        auto col = [dark](ccColor3B c, float alpha) {
            return ccColor4F{std::max(0.f, c.r / 255.f - dark), std::max(0.f, c.g / 255.f - dark),
                             std::max(0.f, c.b / 255.f - dark), alpha};
        };
        ccColor3B oc = b.click == 1 ? ccColor3B{0, 255, 0} : b.click == 2 ? ccColor3B{0, 255, 255} : kPlayerCol;
        CCPoint v[4];
        insetCorners(b.outer, bw, v);
        ch.outer->drawPolygon(v, 4, col(oc, fillA), bw, col(oc, a));
        insetCorners(b.inner, bw, v);
        ch.inner->drawPolygon(v, 4, col(kSolidCol, fillA), bw, col(kSolidCol, a));
    }

    void redrawChunk(TrailChunk& ch, int s) {
        ch.shade = s;
        ch.outer->clear();
        ch.inner->clear();
        float dark = shadeDark(s);
        for (auto const& b : ch.boxes) drawChunkBox(ch, b, dark);
    }

    // one player's trail for this frame: drop old chunks, draw the new boxes, darken, hide what is off screen
    void feedTrail(TrailDraw& d, std::deque<TrailBox> const& t, bool relook, float x0, float x1) {
        if (t.empty()) {
            for (auto& ch : d.chunks) removeChunk(ch);
            d.chunks.clear();
            d.hasLast = false;
            return;
        }
        uint32_t oldest = t.front().seq, newest = t.back().seq;
        while (!d.chunks.empty() && d.chunks.front().lastSeq < oldest) {     // all its boxes are too old
            removeChunk(d.chunks.front());
            d.chunks.pop_front();
        }
        if (d.chunks.empty()) d.hasLast = false;
        // the boxes added since the last frame (always at the end)
        size_t start = t.size();
        while (start > 0 && t[start - 1].seq > d.handled) --start;
        for (size_t i = start; i < t.size(); ++i) {
            auto const& b = t[i];
            d.handled = b.seq;
            if (d.hasLast && !b.click) {
                float dx = std::fabs(b.outer.origin.x - d.last.outer.origin.x);
                float dy = std::fabs(b.outer.origin.y - d.last.outer.origin.y);
                bool resized = std::fabs(b.outer.size.width - d.last.outer.size.width) > 0.05f ||
                               std::fabs(b.outer.size.height - d.last.outer.size.height) > 0.05f;
                if (!resized && dx < kTrailGap && dy < kTrailGap) continue;
            }
            if (d.chunks.empty() || d.chunks.back().boxes.size() >= chunkBoxes()) {
                TrailChunk fresh;
                fresh.outer = kt::newDrawNode();
                fresh.inner = kt::newDrawNode();
                g_outerRoot->addChild(fresh.outer);
                g_innerRoot->addChild(fresh.inner);
                d.chunks.push_back(std::move(fresh));
            }
            auto& ch = d.chunks.back();
            ch.boxes.push_back(b);
            ch.lastSeq = b.seq;
            ch.minX = std::min(ch.minX, b.outer.getMinX());
            ch.maxX = std::max(ch.maxX, b.outer.getMaxX());
            drawChunkBox(ch, b, shadeDark(ch.shade));
            d.last = b;
            d.hasLast = true;
        }
        // older chunks get darker step by step; chunks off screen are not rendered
        long long limit = std::max(1, trailLimit());
        for (auto& ch : d.chunks) {
            long long age = static_cast<long long>(newest) - static_cast<long long>(ch.lastSeq);
            int s = static_cast<int>(std::clamp(age * kShades / limit, 0LL, static_cast<long long>(kShades - 1)));
            if (s != ch.shade || relook) redrawChunk(ch, s);
            bool vis = ch.maxX >= x0 && ch.minX <= x1;
            ch.outer->setVisible(vis);
            ch.inner->setVisible(vis);
        }
    }

    // The trail of this frame (level or editor). `parent` is the hitbox draw node; the chunks are its children,
    // so they are drawn above the hitboxes and go away with it.
    void trailFrame(CCNode* parent, bool on, float x0, float x1) {
        if (parent != g_trailParent) {
            forgetTrailNodes();                  // the old chunks belong to the old node
            g_trailParent = parent;
        }
        if (!parent) return;
        if (!on || g_trailDropPending) {
            removeTrailChunks();
            g_trailDropPending = false;
            if (!on) return;
        }
        if (!g_outerRoot) {
            g_outerRoot = CCNode::create();
            g_innerRoot = CCNode::create();
            parent->addChild(g_outerRoot, 1);
            parent->addChild(g_innerRoot, 2);
        }
        long long look = trailLookKey();
        bool relook = look != g_trailLook;
        g_trailLook = look;
        feedTrail(g_draw[0], g_trail1, relook, x0, x1);
        feedTrail(g_draw[1], g_trail2, relook, x0, x1);
    }

    void push(std::deque<TrailBox>& t, PlayerObject* p, uint8_t& click) {
        if (!p || p->m_isDead) return;          // a dead player has no hitbox
        auto outer = playerOuter(p);
        if (!sanePlayerBox(outer)) return;
        t.push_back({outer, playerInner(p), click, ++g_seq});
        click = 0;
        // "Trail length (ticks)": how many ticks are kept (480 = 2 s at 240 TPS, like QOLMod)
        int limit = trailLimit();
        while (static_cast<int>(t.size()) > limit) t.pop_front();
    }
    // Switched on: the trail starts empty. Before, the boxes from the last time the trail was on were kept and
    // showed up as a long block of boxes where it had been switched off (also while paused in the menu).
    bool g_trailWasOn = false;
    void syncTrailSwitch() {
        bool on = Cfg::get().hitboxTrail;
        if (on && !g_trailWasOn) {
            g_trail1.clear();
            g_trail2.clear();
            g_pendingClick[0] = g_pendingClick[1] = 0;
        }
        g_trailWasOn = on;
    }
}

// Called once per physics tick (Hooks.cpp): the trail gets one box per tick.
// (the level or the editor's playtest)
void onTick(GJBaseGameLayer* pl) {
    auto& c = Cfg::get();
    if (!pl->m_player1) return;
    bool dual = pl->m_gameState.m_isDualMode;
    // a very high TPS: only every n-th tick is stored (see trailStride); a press / release tick always is
    int stride = trailStride();
    bool clickTick = g_pendingClick[0] || g_pendingClick[1];
    if (stride > 1 && !clickTick && (++g_tickNo % static_cast<unsigned>(stride)) != 0) return;
    if (c.hitborders) {
        pushCenter(g_center1, pl->m_player1);
        if (dual) pushCenter(g_center2, pl->m_player2);
        else g_center2.clear();
    }
    syncTrailSwitch();
    if (!c.hitboxTrail) return;
    push(g_trail1, pl->m_player1, g_pendingClick[0]);
    if (dual) push(g_trail2, pl->m_player2, g_pendingClick[1]);
    else g_trail2.clear();
}

namespace {
    void clearTrailData() {
        g_trail1.clear();
        g_trail2.clear();
        g_center1.clear();
        g_center2.clear();
        g_clicks.clear();
        g_pendingClick[0] = g_pendingClick[1] = 0;
    }
}

// New level: the object cache and the draw nodes belong to the old one (which may already be gone: its trail
// chunks are forgotten, never touched).
void enter() {
    g_owner = nullptr;
    g_count = 0;
    g_sorted.clear();
    g_node = nullptr;
    forgetTrailNodes();
    clearTrailData();
}

// Every death / restart: only the trails. The object cache stays (sorting the whole level again on every
// death caused a hitch each time). The drawn trail chunks are removed with the next frame's drawing.
void reset() {
    clearTrailData();
    g_trailDropPending = true;
}

// a click or release (yours, the bot's or the autoclicker's): the next trail box is green (press) or cyan
// (release), and with hitborders a dot on the yellow line
void onClick(GJBaseGameLayer* pl, bool down, bool p1) {
    if (!pl || !pl->m_player1) return;
    g_pendingClick[p1 ? 0 : 1] = down ? 1 : 2;
    if (!Cfg::get().hitborders || !p1) return;
    g_clicks.push_back(pl->m_player1->getPosition());
    while (g_clicks.size() > 200) g_clicks.pop_front();
    // dots that are older than the yellow line are dropped with it
    if (!g_center1.empty()) {
        float oldest = g_center1.front().x;
        while (!g_clicks.empty() && g_clicks.front().x < oldest - 1.f) g_clicks.pop_front();
    }
}

static void drawAll(PlayLayer* pl, CCDrawNode* node, Cfg const& c, bool deathShow);

namespace {
    // you just died (the death effect / the wait until the respawn)
    bool playerDead(PlayLayer* pl) {
        if (pl->m_player1 && pl->m_player1->m_isDead) return true;
        return pl->m_gameState.m_isDualMode && pl->m_player2 && pl->m_player2->m_isDead;
    }
}

void update(PlayLayer* pl) {
    auto& c = Cfg::get();
    syncTrailSwitch();          // switched on in the menu (game paused): no old boxes are drawn
    // GD's own automatic "hitboxes on death" is replaced by the toolkit's switch (see Hooks.cpp)
    pl->m_hitboxesOnDeath = false;
    // "Hitboxes on death": the hitboxes (objects + player) appear when you die, even with "Hitboxes" off
    bool deathShow = c.deathHitboxes && playerDead(pl);
    static bool s_drawn = false;
    if (!c.hitboxes && !c.playerHitbox && !c.hitboxTrail && !c.hitborders && !deathShow) {
        if (s_drawn && g_node) {
            g_node->clear();                         // nothing on: no work at all after the first clear
            trailFrame(g_node, false, 0.f, 0.f);
        }
        s_drawn = false;
        return;
    }
    if (path::simulating() || !pl->m_player1 || !pl->m_objectLayer) return;
    auto node = getNode(pl);
    node->clear();
    s_drawn = true;
    // never take the game down because of an overlay (e.g. out of memory on an extreme level); the reason goes
    // to the Geode log (a few times only) so a vanishing overlay can be traced
    static int s_errors = 0;
    try {
        drawAll(pl, node, c, deathShow);
    } catch (std::exception const& e) {
        node->clear();
        if (s_errors++ < 5) log::warn("[hitbox] drawing failed: {}", e.what());
    } catch (...) {
        node->clear();
        if (s_errors++ < 5) log::warn("[hitbox] drawing failed (unknown error)");
    }
}

static void drawAll(PlayLayer* pl, CCDrawNode* node, Cfg const& c, bool deathShow) {
    ensureCache(pl);
    float x0, x1;
    viewRange(pl, x0, x1);

    // Hitborders and hitboxes are independent: turn both on to get the NaN look (merged danger area underneath,
    // the real object hitboxes drawn on top). Anything drawn later ends up above what was drawn before.
    if (c.hitborders) drawHitborders(node, pl);

    // object hitboxes like GD's own (practice mode): outlines only - spikes / saws red, blocks blue, the rest green
    bool objects = c.hitboxes || deathShow;
    if (objects) forNear(x0, x1, [&](GameObject* obj) { drawObject(node, obj, 1.f, kindOf(obj)); });
    // the player hitbox works on its own (no need to turn on "Show hitboxes")
    if (c.playerHitbox || objects) {
        drawPlayer(node, pl->m_player1, 1.f);
        if (pl->m_gameState.m_isDualMode) drawPlayer(node, pl->m_player2, 1.f);
    }

    // the trail: its own chunks above all of this, only the new boxes are drawn (see trailFrame)
    trailFrame(node, c.hitboxTrail, x0, x1);
}

// Level editor (also while building, not only in playtest): every object on screen gets its hitbox; in a
// playtest also the player and the trail. Objects are added / moved all the time while building, so nothing
// is cached here - the editor's objects are simply checked against the visible area every frame.
void updateEditor(LevelEditorLayer* ed) {
    auto& c = Cfg::get();
    if (!ed || !ed->m_objectLayer) return;
    syncTrailSwitch();
    auto node = static_cast<CCDrawNode*>(ed->m_objectLayer->getChildByID(kNodeId));
    bool playing = ed->m_playbackMode != PlaybackMode::Not;
    bool any = c.hitboxes || c.playerHitbox || (playing && c.hitboxTrail);
    if (!any) {
        if (node) {
            node->clear();
            trailFrame(node, false, 0.f, 0.f);
        }
        return;
    }
    if (!node) {
        node = kt::newDrawNode();
        node->setID(kNodeId);
        ed->m_objectLayer->addChild(node, 9999);
    }
    node->clear();
    static int s_errors = 0;
    try {
        float x0, x1, y0, y1;
        viewRange(ed, x0, x1, &y0, &y1);
        // the trail: its own chunks, only the new boxes are drawn (see trailFrame)
        trailFrame(node, playing && c.hitboxTrail, x0, x1);
        if (c.hitboxes && ed->m_objects) {
            for (auto obj : CCArrayExt<GameObject*>(ed->m_objects)) {
                if (!obj || obj->m_isNoTouch) continue;
                auto kind = editorKind(obj);
                if (kind == Kind::Skip) continue;
                auto r = objRect(obj);
                if (!validRect(r)) continue;
                if (r.getMaxX() < x0 || r.getMinX() > x1 || r.getMaxY() < y0 || r.getMinY() > y1) continue;
                drawObject(node, obj, 1.f, kind);
            }
        }
        // the player box also while building (at the editor's start position), like the reference picture
        if (c.playerHitbox || c.hitboxes) {
            drawPlayer(node, ed->m_player1, 1.f);
            if (ed->m_gameState.m_isDualMode) drawPlayer(node, ed->m_player2, 1.f);
        }
    } catch (...) {
        node->clear();
        if (s_errors++ < 5) log::warn("[hitbox] editor drawing failed");
    }
}

} // namespace kt::hitbox
