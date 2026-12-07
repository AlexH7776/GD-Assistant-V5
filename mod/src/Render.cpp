#include "Render.hpp"

#include "LevelBridge.hpp"
#include "recipe/RecipeEngine.hpp"

#include <Geode/binding/ColorAction.hpp>
#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/GJEffectManager.hpp>
#include <Geode/binding/GJSpriteColor.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/LevelSettingsObject.hpp>
#include <Geode/binding/DrawGridLayer.hpp>
#include <Geode/binding/PlayerObject.hpp>
#include <Geode/utils/base64.hpp>
#include <Geode/utils/file.hpp>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>

using namespace geode::prelude;

namespace cgd::render {

static matjson::Value error(std::string msg) {
    auto e = matjson::Value::object();
    e["error"] = std::move(msg);
    return e;
}

static GJEffectManager* effects(LevelEditorLayer* lel) {
    if (lel->m_levelSettings && lel->m_levelSettings->m_effectManager) return lel->m_levelSettings->m_effectManager;
    return lel->m_effectManager;
}

static ccColor3B channelColor(LevelEditorLayer* lel, int id, ccColor3B fallback) {
    auto em = effects(lel);
    if (!em) return fallback;
    auto action = em->getColorAction(id);
    return action ? action->m_fromColor : fallback;
}

// Minimal PNG writer (uncompressed deflate blocks). Only used if cocos can't
// write a JPEG (e.g. a save path it can't open); the helper re-compresses it.
static std::vector<std::uint8_t> rawPng(CCImage* img) {
    int w = img->getWidth(), h = img->getHeight();
    int bpp = img->hasAlpha() ? 4 : 3;
    unsigned char const* px = img->getData();
    std::vector<std::uint8_t> out;
    if (!px || w <= 0 || h <= 0) return out;

    static std::uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (std::uint32_t n = 0; n < 256; ++n) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[n] = c;
        }
        init = true;
    }
    auto be32 = [](std::vector<std::uint8_t>& v, std::uint32_t x) {
        v.push_back(x >> 24); v.push_back(x >> 16); v.push_back(x >> 8); v.push_back(x);
    };
    auto chunk = [&](char const* type, std::vector<std::uint8_t> const& data) {
        be32(out, static_cast<std::uint32_t>(data.size()));
        size_t start = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), data.begin(), data.end());
        std::uint32_t c = 0xFFFFFFFFu;
        for (size_t i = start; i < out.size(); ++i) c = table[(c ^ out[i]) & 0xFF] ^ (c >> 8);
        be32(out, c ^ 0xFFFFFFFFu);
    };

    static constexpr std::uint8_t SIG[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    out.insert(out.end(), SIG, SIG + 8);
    std::vector<std::uint8_t> ihdr;
    be32(ihdr, w); be32(ihdr, h);
    ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0}); // 8-bit RGB
    chunk("IHDR", ihdr);

    // raw scanlines (filter 0) as RGB
    std::vector<std::uint8_t> raw;
    raw.reserve(static_cast<size_t>(h) * (w * 3 + 1));
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);
        auto row = px + static_cast<size_t>(y) * w * bpp;
        for (int x = 0; x < w; ++x) {
            raw.push_back(row[x * bpp]);
            raw.push_back(row[x * bpp + 1]);
            raw.push_back(row[x * bpp + 2]);
        }
    }
    std::vector<std::uint8_t> z = {0x78, 0x01};
    std::uint32_t a = 1, b = 0;
    for (auto byte : raw) {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    for (size_t pos = 0; pos < raw.size() || pos == 0;) {
        size_t len = std::min<size_t>(65535, raw.size() - pos);
        bool last = pos + len >= raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(len & 0xFF); z.push_back(len >> 8);
        z.push_back(~len & 0xFF); z.push_back((~len >> 8) & 0xFF);
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + len);
        pos += len;
        if (last) break;
    }
    be32(z, (b << 16) | a);
    chunk("IDAT", z);
    chunk("IEND", {});
    return out;
}

static std::vector<std::uint8_t> readAndRemove(std::string const& path) {
    std::vector<std::uint8_t> data;
    {
        std::ifstream in(path, std::ios::binary);
        if (!in) return data;
        data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::remove(path.c_str());
    return data;
}

// Turns the render texture into base64 JPEG (or PNG as a fallback).
static bool encode(CCRenderTexture* rt, matjson::Value& out, std::string& err) {
    CCImage* img = rt->newCCImage(true);
    if (!img) {
        err = "couldn't read the rendered picture";
        return false;
    }
    std::vector<std::uint8_t> bytes;
    std::string mime = "image/jpeg";
    auto dir = Mod::get()->getSaveDir();
    (void)utils::file::createDirectoryAll(dir);
    for (auto const& path : {(dir / "claude-view.jpg").string(), std::string("claude-gd-view.jpg")}) {
        if (img->saveToFile(path.c_str(), true)) {
            bytes = readAndRemove(path);
            if (bytes.size() > 3 && bytes[0] == 0xFF && bytes[1] == 0xD8) break;
            bytes.clear();
        }
    }
    if (bytes.empty()) {
        bytes = rawPng(img);
        mime = "image/png";
    }
    int w = img->getWidth();
    int h = img->getHeight();
    img->release();
    if (bytes.empty()) {
        err = "couldn't encode the rendered picture";
        return false;
    }
    out["image"] = utils::base64::encode(std::span<std::uint8_t const>(bytes.data(), bytes.size()), utils::base64::Base64Variant::Normal);
    out["mime"] = mime;
    out["width_px"] = w;
    out["height_px"] = h;
    return true;
}

static CCLabelBMFont* smallLabel(std::string const& text, float heightPts, ccColor3B color) {
    auto label = CCLabelBMFont::create(text.c_str(), "chatFont.fnt");
    float h = label->getContentSize().height;
    if (h > 0) label->setScale(heightPts / h);
    label->setColor(color);
    return label;
}

// GD's sprite builder normally fills `arr`; if it didn't, find the copies among
// the sprite's children.
static void collectObjects(CCSprite* spr, CCArray* arr) {
    if (!spr || arr->count() > 0) return;
    for (auto child : CCArrayExt<CCNode*>(spr->getChildren())) {
        if (auto obj = typeinfo_cast<GameObject*>(child)) arr->addObject(obj);
    }
}

// How a color channel draws: additive blending and its opacity.
struct ChannelLook {
    bool blending = false;
    GLubyte opacity = 255;
};

static ChannelLook channelLook(LevelEditorLayer* lel, GJSpriteColor* color) {
    ChannelLook look;
    auto em = effects(lel);
    if (!color || !em) return look;
    int id = color->getColorMode();
    if (id <= 0 || id > 1101 || !em->colorExists(id)) return look;
    auto action = em->getColorAction(id);
    if (!action) return look;
    look.blending = action->m_blending;
    look.opacity = static_cast<GLubyte>(std::lround(std::clamp(action->m_fromOpacity, 0.f, 1.f) * 255.f));
    return look;
}

// Makes the copies look like they do in the level. GD only marks objects for
// blending when it sorts them into the level's own draw layers, which these
// copies never go through, so blending and channel opacity are applied here.
static void styleCopies(LevelEditorLayer* lel, CCArray* objects) {
    lel->updateObjectColors(objects);
    ccBlendFunc const additive = {GL_SRC_ALPHA, GL_ONE};
    for (auto o : CCArrayExt<GameObject*>(objects)) {
        o->setVisible(true);
        auto base = channelLook(lel, o->m_baseColor);
        auto detail = channelLook(lel, o->m_detailColor);
        o->setOpacity(base.opacity);
        if (base.blending) o->setBlendFunc(additive);
        if (o->m_colorSprite) {
            o->m_colorSprite->setOpacity(detail.opacity);
            if (detail.blending) o->m_colorSprite->setBlendFunc(additive);
        }
    }
}

static double niceStep(double span) {
    static constexpr double STEPS[] = {30, 60, 150, 300, 600, 1500, 3000, 6000, 15000, 30000};
    for (double s : STEPS) {
        if (span / s <= 10) return s;
    }
    return 60000;
}

// ---------------------------------------------------------------------------
// Level pictures. A painter puts the level's objects into the picture; the
// frame around them (background, ground, grid, labels) is shared.

namespace {

struct Region {
    double minX, maxX, minY, maxY;
    double spanX() const { return maxX - minX; }
    double spanY() const { return maxY - minY; }
};

class Painter {
public:
    virtual ~Painter() = default;
    // Background (channel 1000) and ground (1001) colors to use.
    virtual ccColor3B bgColor() = 0;
    virtual ccColor3B groundColor() = 0;
    // Draws the objects so that level point (minX, minY) lands at (L, B) and
    // one level unit is `s` points. Called between rt->begin() and rt->end().
    virtual void paint(float L, float B, double s) = 0;

    std::string error;   // set if this painter can't be used
    int drawn = 0;       // objects in the region it drew
};

// Draws copies of the objects with GD's custom-object sprite builder. Safe,
// but knows nothing about the level around the objects: start colors only.
class CopiesPainter : public Painter {
    LevelEditorLayer* m_lel;
    Region m_r;
    CCSprite* m_spr = nullptr;
    double m_fit = 1.0;
    CCPoint m_base = {0.f, 0.f};

public:
    CopiesPainter(LevelEditorLayer* lel, Region r) : m_lel(lel), m_r(r) {
        auto ui = lel->m_editorUI;
        auto off = bridge::levelOffset(lel);
        double const pad = 150;
        std::string str;
        std::vector<std::pair<int, CCPoint>> inputs;
        if (lel->m_objects) {
            for (auto obj : CCArrayExt<GameObject*>(lel->m_objects)) {
                auto p = obj->getPosition() + off;
                if (p.x < r.minX - pad || p.x > r.maxX + pad || p.y < r.minY - pad || p.y > r.maxY + pad) continue;
                if (inputs.size() >= 20000) {
                    error = "too many objects in that area to draw at once; view a smaller region";
                    return;
                }
                str += obj->getSaveString(lel);
                str += ';';
                inputs.emplace_back(obj->m_objectID, p);
                if (p.x >= r.minX && p.x <= r.maxX && p.y >= r.minY && p.y <= r.maxY) ++drawn;
            }
        }
        if (inputs.empty()) return;

        // The copies sit somewhere inside the sprite GD builds; work out how
        // sprite coordinates map to level coordinates: level = fit * local + base.
        auto arr = CCArray::create();
        m_spr = ui->spriteFromObjectString(str, false, false, static_cast<int>(inputs.size()) + 10, arr, nullptr, nullptr);
        collectObjects(m_spr, arr);
        if (!m_spr || arr->count() == 0) {
            m_spr = nullptr;
            return;
        }
        m_spr->retain();
        styleCopies(lel, arr);
        m_spr->setAnchorPoint({0.f, 0.f});
        m_spr->setPosition({0.f, 0.f});
        m_spr->setScale(1.f);
        std::vector<CCPoint> locals;
        locals.reserve(arr->count());
        for (auto o : CCArrayExt<GameObject*>(arr)) {
            auto parent = o->getParent();
            CCPoint world = parent ? parent->convertToWorldSpace(o->getPosition()) : o->getPosition();
            locals.push_back(m_spr->convertToNodeSpace(world));
        }
        if (locals.size() == inputs.size()) {
            // Same set of objects: the mapping is order-independent (means + spread).
            double lx = 0, ly = 0, ix = 0, iy = 0;
            for (size_t i = 0; i < locals.size(); ++i) {
                lx += locals[i].x; ly += locals[i].y;
                ix += inputs[i].second.x; iy += inputs[i].second.y;
            }
            double n = static_cast<double>(locals.size());
            lx /= n; ly /= n; ix /= n; iy /= n;
            double lsx = 0, lsy = 0, isx = 0, isy = 0;
            for (size_t i = 0; i < locals.size(); ++i) {
                lsx += std::fabs(locals[i].x - lx); lsy += std::fabs(locals[i].y - ly);
                isx += std::fabs(inputs[i].second.x - ix); isy += std::fabs(inputs[i].second.y - iy);
            }
            if (lsx >= lsy && lsx > 1e-3 && isx > 1e-3) m_fit = isx / lsx;
            else if (lsy > 1e-3 && isy > 1e-3) m_fit = isy / lsy;
            if (!(m_fit > 0.2 && m_fit < 5.0)) m_fit = 1.0;
            m_base = CCPoint(static_cast<float>(ix - m_fit * lx), static_cast<float>(iy - m_fit * ly));
        }
        else {
            // GD skipped some objects: match them up in order by object ID.
            std::vector<float> dxs, dys;
            unsigned ai = 0;
            for (size_t ii = 0; ii < inputs.size() && ai < arr->count() && dxs.size() < 25; ++ii) {
                auto o = static_cast<GameObject*>(arr->objectAtIndex(ai));
                if (o->m_objectID != inputs[ii].first) continue;
                dxs.push_back(inputs[ii].second.x - locals[ai].x);
                dys.push_back(inputs[ii].second.y - locals[ai].y);
                ++ai;
            }
            if (dxs.empty()) {
                error = "couldn't line up the picture with the level";
                return;
            }
            std::nth_element(dxs.begin(), dxs.begin() + dxs.size() / 2, dxs.end());
            std::nth_element(dys.begin(), dys.begin() + dys.size() / 2, dys.end());
            m_base = CCPoint(dxs[dxs.size() / 2], dys[dys.size() / 2]);
        }
    }

    ~CopiesPainter() override {
        if (m_spr) m_spr->release();
    }

    ccColor3B bgColor() override { return channelColor(m_lel, 1000, {40, 125, 255}); }
    ccColor3B groundColor() override { return channelColor(m_lel, 1001, {0, 102, 255}); }

    void paint(float L, float B, double s) override {
        if (!m_spr) return;
        m_spr->setScale(static_cast<float>(s * m_fit));
        m_spr->setPosition({
            static_cast<float>(L + (m_base.x - m_r.minX) * s),
            static_cast<float>(B + (m_base.y - m_r.minY) * s),
        });
        m_spr->visit();
    }
};

// Photographs the editor's own drawing of the level. For the moment of the
// picture (all inside one call, so no frame is ever shown like this) it:
//   - points the editor's camera at the region so GD loads its objects,
//   - turns on preview mode with the preview position in the region, so color
//     triggers (and the rest of GD's editor preview) apply there,
//   - shows all editor layers,
// then draws the object layer into the picture and puts everything back the
// way GD itself would (the same steps GD runs when the editor opens).
class EditorPainter : public Painter {
    LevelEditorLayer* m_lel;
    Region m_r;
    CCPoint m_off;
    bool m_modified = false;

    CCPoint m_pos;
    float m_scaleX = 1.f, m_scaleY = 1.f;
    bool m_previewMode = false;
    CCPoint m_previewPos;
    short m_layerFilter = -1;
    ccColor3B m_bg = {40, 125, 255}, m_ground = {0, 102, 255};

public:
    double colorX = 0;

    EditorPainter(LevelEditorLayer* lel, Region r, double colorsAtX) : m_lel(lel), m_r(r), colorX(colorsAtX) {
        auto ui = lel->m_editorUI;
        auto layer = lel->m_objectLayer;
        auto em = lel->m_effectManager;
        if (!ui || !layer || !em || !lel->m_drawGridLayer) {
            error = "the editor isn't fully loaded";
            return;
        }
        if (lel->m_playbackMode != PlaybackMode::Not) {
            error = "the user is playtesting";
            return;
        }
        if (lel->m_playbackActive || ui->m_playbackActive) {
            error = "music playback is running in the editor";
            return;
        }
        m_off = bridge::levelOffset(lel);

        // remember what we change
        m_pos = layer->getPosition();
        m_scaleX = layer->getScaleX();
        m_scaleY = layer->getScaleY();
        m_previewMode = lel->m_previewMode;
        m_previewPos = lel->m_previewPosition;
        m_layerFilter = lel->m_currentLayer;
        m_modified = true;

        // colors as they are at colorX
        CCPoint pp(static_cast<float>(colorX - m_off.x), static_cast<float>((r.minY + r.maxY) / 2 - m_off.y));
        if (pp.x == 0.f && pp.y == 0.f) pp.x = 0.01f; // (0, 0) means "no preview position" to GD
        lel->m_previewMode = true;
        lel->m_previewPosition = pp;
        lel->m_currentLayer = -1;

        // camera on the region (zoomed out a bit extra so it's surely all loaded)
        auto win = CCDirector::get()->getWinSize();
        float zoom = static_cast<float>(std::min(win.width / r.spanX(), win.height / r.spanY()) * 0.8);
        zoom = std::clamp(zoom, 0.005f, 4.f);
        layer->setScale(zoom);
        CCPoint center(static_cast<float>((r.minX + r.maxX) / 2 - m_off.x), static_cast<float>((r.minY + r.maxY) / 2 - m_off.y));
        CCPoint target(win.width / 2.f, win.height / 2.f);
        CCPoint now = layer->convertToWorldSpace(center);
        auto parent = layer->getParent();
        CCPoint delta = parent ? parent->convertToNodeSpace(target) - parent->convertToNodeSpace(now) : target - now;
        layer->setPosition(layer->getPosition() + delta);

        lel->updateGameObjects();
        lel->m_updateColorSprites = true;
        lel->updateVisibility(0.f);

        m_bg = em->activeColorForIndex(1000);
        m_ground = em->activeColorForIndex(1001);

        // Did GD load everything in the region?
        int total = 0, active = 0;
        if (lel->m_objects) {
            for (auto obj : CCArrayExt<GameObject*>(lel->m_objects)) {
                auto p = obj->getPosition() + m_off;
                if (p.x < r.minX || p.x > r.maxX || p.y < r.minY || p.y > r.maxY) continue;
                if (obj->m_isGroupDisabled) continue; // hidden by a toggle trigger in the preview
                ++total;
                if (obj->m_isActivated) ++active;
            }
        }
        drawn = active;
        if (total > 0 && active < total * 0.95) {
            error = fmt::format("the editor only loaded {} of the {} objects in that area", active, total);
        }
    }

    ~EditorPainter() override {
        if (!m_modified) return;
        auto lel = m_lel;
        auto layer = lel->m_objectLayer;
        layer->setScaleX(m_scaleX);
        layer->setScaleY(m_scaleY);
        layer->setPosition(m_pos);
        lel->m_currentLayer = m_layerFilter;
        lel->m_previewPosition = m_previewPos;
        lel->m_spawnOrderObjectsChanged = true;
        if (m_previewMode) {
            // GD recomputes the preview for the user's own camera
            lel->m_previewMode = true;
            lel->updateGameObjects();
        }
        else {
            // what GD runs when the editor opens: preview once, then editor mode
            lel->m_previewMode = true;
            lel->updateGameObjects();
            lel->updateEditorMode();
            lel->m_previewMode = false;
        }
        lel->m_updateColorSprites = true;
        lel->updateVisibility(0.f);
    }

    ccColor3B bgColor() override { return m_bg; }
    ccColor3B groundColor() override { return m_ground; }

    void paint(float L, float B, double s) override {
        auto lel = m_lel;
        auto layer = lel->m_objectLayer;
        // editor-only things that live in the object layer
        std::vector<std::pair<CCNode*, bool>> hidden;
        for (CCNode* n : {static_cast<CCNode*>(lel->m_drawGridLayer), static_cast<CCNode*>(lel->m_debugDrawNode),
                          static_cast<CCNode*>(lel->m_player1), static_cast<CCNode*>(lel->m_player2)}) {
            if (!n) continue;
            hidden.emplace_back(n, n->isVisible());
            n->setVisible(false);
        }
        auto pos = layer->getPosition();
        float sx = layer->getScaleX(), sy = layer->getScaleY();

        // level (minX, minY) -> (L, B), s points per unit
        layer->setScale(static_cast<float>(s));
        CCPoint corner(static_cast<float>(m_r.minX - m_off.x), static_cast<float>(m_r.minY - m_off.y));
        CCPoint q = CCPointApplyAffineTransform(corner, layer->nodeToParentTransform());
        layer->setPosition(layer->getPosition() + (CCPoint(L, B) - q));
        layer->visit();

        layer->setScaleX(sx);
        layer->setScaleY(sy);
        layer->setPosition(pos);
        for (auto& [n, vis] : hidden) n->setVisible(vis);
    }
};

} // namespace

static matjson::Value paintLevel(LevelEditorLayer* lel, Region r, int widthPx, bool grid, Painter& painter) {
    double spanX = r.spanX(), spanY = r.spanY();
    widthPx = std::clamp(widthPx, 256, 1400);
    int heightPx = static_cast<int>(std::lround(widthPx * spanY / spanX));
    if (heightPx > 1400) {
        widthPx = std::max(64, static_cast<int>(std::lround(widthPx * 1400.0 / heightPx)));
        heightPx = 1400;
    }
    heightPx = std::max(heightPx, 48);
    int const marginL = 46, marginB = 22;
    int imgW = widthPx + marginL, imgH = heightPx + marginB;

    float csf = CCDirector::get()->getContentScaleFactor();
    if (csf <= 0) csf = 1.f;
    float const k = 1.f / csf;               // points per output pixel
    double const s = widthPx * k / spanX;    // points per level unit

    auto rt = CCRenderTexture::create(static_cast<int>(std::ceil(imgW * k)), static_cast<int>(std::ceil(imgH * k)),
                                      kCCTexture2DPixelFormat_RGBA8888);
    if (!rt) return error("couldn't create a render target");

    auto bg = painter.bgColor();
    auto ground = painter.groundColor();
    auto view = bridge::viewInfo(lel);
    double groundY = view.contains("ground_y") ? view["ground_y"] : 90.0;

    float L = marginL * k, B = marginB * k;      // level area origin, in points
    float W = widthPx * k, H = heightPx * k;     // level area size, in points

    rt->beginWithClear(bg.r / 255.f, bg.g / 255.f, bg.b / 255.f, 1.f);

    // ground
    double gTop = (groundY - r.minY) * s;
    if (gTop > 0) {
        auto g = CCLayerColor::create({ground.r, ground.g, ground.b, 255}, W, static_cast<float>(std::min<double>(gTop, H)));
        g->setPosition({L, B});
        g->visit();
    }

    // objects
    painter.paint(L, B, s);

    // grid + labels
    auto draw = CCDrawNode::create();
    double step = niceStep(std::max(spanX, spanY));
    if (grid) {
        ccColor4F faint = {1.f, 1.f, 1.f, .12f};
        ccColor4F strong = {1.f, 1.f, 1.f, .35f};
        float thin = .5f * k, thick = .9f * k;
        if (spanX / 30 <= 160) {
            for (double x = std::ceil(r.minX / 30) * 30; x <= r.maxX; x += 30) {
                bool major = std::fmod(std::fabs(x), step) < 1e-6;
                float px = static_cast<float>(L + (x - r.minX) * s);
                draw->drawSegment({px, B}, {px, B + H}, major ? thick : thin, major ? strong : faint);
            }
            for (double y = std::ceil(r.minY / 30) * 30; y <= r.maxY; y += 30) {
                bool major = std::fmod(std::fabs(y), step) < 1e-6;
                float py = static_cast<float>(B + (y - r.minY) * s);
                draw->drawSegment({L, py}, {L + W, py}, major ? thick : thin, major ? strong : faint);
            }
        }
        else {
            for (double x = std::ceil(r.minX / step) * step; x <= r.maxX; x += step) {
                float px = static_cast<float>(L + (x - r.minX) * s);
                draw->drawSegment({px, B}, {px, B + H}, thick, strong);
            }
            for (double y = std::ceil(r.minY / step) * step; y <= r.maxY; y += step) {
                float py = static_cast<float>(B + (y - r.minY) * s);
                draw->drawSegment({L, py}, {L + W, py}, thick, strong);
            }
        }
    }
    // ground line
    if (groundY >= r.minY && groundY <= r.maxY) {
        float py = static_cast<float>(B + (groundY - r.minY) * s);
        draw->drawSegment({L, py}, {L + W, py}, 1.f * k, {1.f, 1.f, 1.f, .7f});
    }
    draw->visit();

    // margins with coordinate labels
    auto left = CCLayerColor::create({18, 18, 24, 255}, L, imgH * k);
    left->setPosition({0.f, 0.f});
    left->visit();
    auto bottom = CCLayerColor::create({18, 18, 24, 255}, imgW * k, B);
    bottom->setPosition({0.f, 0.f});
    bottom->visit();
    float labelH = 12.f * k;
    for (double x = std::ceil(r.minX / step) * step; x <= r.maxX; x += step) {
        auto lbl = smallLabel(fmt::format("{}", static_cast<long long>(x)), labelH, {220, 220, 230});
        lbl->setAnchorPoint({.5f, .5f});
        lbl->setPosition({static_cast<float>(L + (x - r.minX) * s), B / 2.f});
        lbl->visit();
    }
    for (double y = std::ceil(r.minY / step) * step; y <= r.maxY; y += step) {
        auto lbl = smallLabel(fmt::format("{}", static_cast<long long>(y)), labelH, {220, 220, 230});
        lbl->setAnchorPoint({1.f, .5f});
        lbl->setPosition({L - 3.f * k, static_cast<float>(B + (y - r.minY) * s)});
        lbl->visit();
    }

    rt->end();

    auto out = matjson::Value::object();
    std::string err;
    if (!encode(rt, out, err)) return error(err);
    auto region = matjson::Value::object();
    region["min_x"] = r.minX;
    region["max_x"] = r.maxX;
    region["min_y"] = r.minY;
    region["max_y"] = r.maxY;
    out["region"] = region;
    out["layout"] = fmt::format(
        "The level area is {}x{} px starting {} px from the left edge and ending {} px above the bottom edge "
        "(the dark strips hold coordinate labels). {:.3f} px per unit.",
        widthPx, heightPx, marginL, marginB, static_cast<double>(widthPx) / spanX
    );
    out["objects_drawn"] = painter.drawn;
    out["ground_y"] = groundY;
    return out;
}

matjson::Value level(LevelEditorLayer* lel, double minX, double maxX, double minY, double maxY, int widthPx, bool grid,
                     std::string const& method, std::optional<double> colorsAtX) {
    if (!lel->m_editorUI) return error("the editor isn't open");
    if (!(maxX > minX) || !(maxY > minY)) return error("region must have max_x > min_x and max_y > min_y");
    Region r{minX, maxX, minY, maxY};
    if (r.spanX() > 60000 || r.spanY() > 20000) return error("region is too big; view at most 60000 x 20000 units at once");

    bool tryEditor = method == "editor" ||
        (method != "copies" && Mod::get()->getSettingValue<std::string>("camera") != "Copies");
    std::string fallback;
    if (tryEditor) {
        double cx = colorsAtX.value_or((minX + maxX) / 2);
        matjson::Value out;
        {
            EditorPainter painter(lel, r, cx);
            if (painter.error.empty()) out = paintLevel(lel, r, widthPx, grid, painter);
            else fallback = painter.error;
        } // the editor is put back here
        if (fallback.empty()) {
            if (!out.contains("error")) {
                out["method"] = "editor";
                out["colors_at_x"] = std::round(cx);
                out["note"] = "Drawn by the editor itself in preview mode: color triggers, copy colors and blending are "
                              "applied as they are when the player reaches colors_at_x. Objects the user has selected "
                              "are tinted green. Shaders and the player aren't shown.";
            }
            return out;
        }
        if (method == "editor") return error("the editor camera couldn't take this picture: " + fallback);
    }

    CopiesPainter painter(lel, r);
    if (!painter.error.empty()) return error(painter.error);
    auto out = paintLevel(lel, r, widthPx, grid, painter);
    if (out.contains("error")) return out;
    out["method"] = "copies";
    out["note"] = "Drawn from copies of the objects with the level's start colors and blending; color triggers are not applied.";
    if (!fallback.empty()) out["fallback_reason"] = "The editor camera couldn't be used (" + fallback + "), so this picture uses copies.";
    return out;
}

matjson::Value preview(LevelEditorLayer* lel, std::vector<int> const& ids, int columns) {
    auto ui = lel->m_editorUI;
    if (!ui) return error("the editor isn't open");
    if (ids.empty()) return error("no ids");
    columns = std::clamp(columns, 1, 10);
    int const n = static_cast<int>(ids.size());
    int const rows = (n + columns - 1) / columns;
    int const cell = 96, labelH = 18;
    int imgW = columns * cell, imgH = rows * (cell + labelH);

    float csf = CCDirector::get()->getContentScaleFactor();
    if (csf <= 0) csf = 1.f;
    float const k = 1.f / csf;

    auto rt = CCRenderTexture::create(static_cast<int>(std::ceil(imgW * k)), static_cast<int>(std::ceil(imgH * k)),
                                      kCCTexture2DPixelFormat_RGBA8888);
    if (!rt) return error("couldn't create a render target");

    std::vector<matjson::Value> missing;
    auto cellOrigin = [&](int i) {
        int col = i % columns, row = i / columns;
        return CCPoint(col * cell * k, (imgH - (row + 1) * (cell + labelH)) * k);
    };
    rt->beginWithClear(42 / 255.f, 44 / 255.f, 52 / 255.f, 1.f);

    // cell frames first, objects on top
    auto draw = CCDrawNode::create();
    for (int i = 0; i < n; ++i) {
        auto o = cellOrigin(i);
        CCPoint verts[4] = {{o.x + 2 * k, o.y + labelH * k}, {o.x + (cell - 2) * k, o.y + labelH * k},
                            {o.x + (cell - 2) * k, o.y + (cell + labelH - 2) * k}, {o.x + 2 * k, o.y + (cell + labelH - 2) * k}};
        draw->drawPolygon(verts, 4, {0.f, 0.f, 0.f, .25f}, .5f * k, {1.f, 1.f, 1.f, .15f});
    }
    draw->visit();

    for (int i = 0; i < n; ++i) {
        auto o = cellOrigin(i);
        auto arr = CCArray::create();
        auto spr = ui->spriteFromObjectString(fmt::format("1,{},2,0,3,0", ids[i]), true, false, 1, arr, nullptr, nullptr);
        collectObjects(spr, arr);
        auto size = spr ? spr->getContentSize() : CCSize(0.f, 0.f);
        if (!spr || arr->count() == 0 || size.width <= 0 || size.height <= 0) {
            missing.push_back(ids[i]);
        }
        else {
            styleCopies(lel, arr);
            float inner = (cell - 14) * k;
            float sc = std::min({inner / size.width, inner / size.height, 3.f});
            spr->setAnchorPoint({.5f, .5f});
            spr->setScale(sc);
            spr->setPosition({o.x + cell * k / 2.f, o.y + (labelH + cell / 2.f) * k});
            spr->visit();
        }
        auto lbl = smallLabel(std::to_string(ids[i]), 13.f * k, {235, 235, 240});
        lbl->setPosition({o.x + cell * k / 2.f, o.y + labelH * k / 2.f});
        lbl->visit();
    }
    rt->end();

    auto out = matjson::Value::object();
    std::string err;
    if (!encode(rt, out, err)) return error(err);
    out["ids"] = matjson::Value(std::vector<matjson::Value>(ids.begin(), ids.end()));
    out["missing"] = matjson::Value(std::move(missing));
    out["note"] = "Each cell shows one object at its default colors, labeled with its ID; cells are in the order given.";
    return out;
}

bool objectMask(LevelEditorLayer* lel, int id, int res, fit::ShapeMask& out) {
    auto ui = lel ? lel->m_editorUI : nullptr;
    if (!ui || id <= 0) return false;
    auto arr = CCArray::create();
    auto spr = ui->spriteFromObjectString(fmt::format("1,{},2,0,3,0", id), true, false, 1, arr, nullptr, nullptr);
    if (!spr) return false;
    collectObjects(spr, arr);
    auto size = spr->getContentSize();
    if (arr->count() == 0 || size.width <= 0 || size.height <= 0) return false;
    styleCopies(lel, arr);

    float csf = CCDirector::get()->getContentScaleFactor();
    if (csf <= 0) csf = 1.f;
    float const k = 1.f / csf;
    int const px = std::clamp(res, 16, 256);
    double const maxSide = std::max(size.width, size.height);
    double const unitsPerPx = maxSide * 1.04 / px; // a little margin around the object
    auto rt = CCRenderTexture::create(static_cast<int>(std::ceil(px * k)), static_cast<int>(std::ceil(px * k)),
                                      kCCTexture2DPixelFormat_RGBA8888);
    if (!rt) return false;
    spr->setAnchorPoint({.5f, .5f});
    spr->setScale(static_cast<float>(k / unitsPerPx));
    spr->setPosition({px * k / 2.f, px * k / 2.f});
    rt->beginWithClear(0.f, 0.f, 0.f, 0.f);
    spr->visit();
    rt->end();

    CCImage* img = rt->newCCImage(true);
    if (!img) return false;
    int w = img->getWidth(), h = img->getHeight();
    unsigned char const* data = img->getData();
    if (!data || !img->hasAlpha() || w <= 0 || h <= 0) {
        img->release();
        return false;
    }
    out.id = id;
    out.w = w;
    out.h = h;
    out.px = unitsPerPx * px / w; // units per image pixel
    out.x0 = -w / 2.0 * out.px;
    out.y0 = -h / 2.0 * out.px;
    out.bits.assign(static_cast<size_t>(w) * h, 0);
    int on = 0;
    int minC = w, maxC = -1, minR = h, maxR = -1; // ink bounds (mask rows, bottom = 0)
    for (int row = 0; row < h; ++row) {
        for (int col = 0; col < w; ++col) {
            // "solid" = what looks solid: many of these sprites have soft, faded
            // edges, and the faded rim mustn't count as covering the letter
            bool solid = data[(static_cast<size_t>(row) * w + col) * 4 + 3] > 191;
            // image rows run top-down; the mask's row 0 is the bottom
            int const mr = h - 1 - row;
            out.bits[static_cast<size_t>(mr) * w + col] = solid ? 1 : 0;
            if (solid) {
                ++on;
                minC = std::min(minC, col);
                maxC = std::max(maxC, col);
                minR = std::min(minR, mr);
                maxR = std::max(maxR, mr);
            }
        }
    }
    img->release();
    if (on == 0) return false;
    // crop to the ink (plus one pixel), so the mask's box is the shape's own box
    // and not the sprite's padded square
    minC = std::max(0, minC - 1);
    minR = std::max(0, minR - 1);
    maxC = std::min(w - 1, maxC + 1);
    maxR = std::min(h - 1, maxR + 1);
    int const cw = maxC - minC + 1, ch = maxR - minR + 1;
    std::vector<uint8_t> cropped(static_cast<size_t>(cw) * ch, 0);
    for (int r = 0; r < ch; ++r) {
        for (int c = 0; c < cw; ++c) {
            cropped[static_cast<size_t>(r) * cw + c] = out.bits[static_cast<size_t>(r + minR) * w + (c + minC)];
        }
    }
    out.x0 += minC * out.px;
    out.y0 += minR * out.px;
    out.w = cw;
    out.h = ch;
    out.bits = std::move(cropped);
    return true;
}

matjson::Value editorUI(LevelEditorLayer* lel, int widthPx, bool grid, bool popups,
                        std::vector<std::pair<std::string, CCRect>> const& marks) {
    auto dir = CCDirector::get();
    auto scene = dir->getRunningScene();
    if (!scene) return error("no scene is running");
    auto win = dir->getWinSize();
    if (win.width <= 0 || win.height <= 0) return error("the window has no size");
    widthPx = std::clamp(widthPx, 256, 1600);
    int const imgW = widthPx;
    int const imgH = std::max(1, static_cast<int>(std::lround(widthPx * win.height / win.width)));

    float csf = dir->getContentScaleFactor();
    if (csf <= 0) csf = 1.f;
    float const k = 1.f / csf;
    float const s = imgW * k / win.width; // screen points -> render-texture points

    auto rt = CCRenderTexture::create(static_cast<int>(std::ceil(imgW * k)), static_cast<int>(std::ceil(imgH * k)),
                                      kCCTexture2DPixelFormat_RGBA8888);
    if (!rt) return error("couldn't create a render target");

    // Hide everything on top of the editor (popups such as the chat) unless asked.
    auto topOf = [&](CCNode* n) -> CCNode* {
        while (n && n->getParent() && n->getParent() != scene) n = n->getParent();
        return n;
    };
    CCNode* keepA = topOf(lel);
    CCNode* keepB = topOf(lel->m_editorUI);
    std::vector<CCNode*> hidden;
    if (!popups) {
        if (auto children = scene->getChildren()) {
            for (auto child : CCArrayExt<CCNode*>(children)) {
                if (child != keepA && child != keepB && child->isVisible()) {
                    child->setVisible(false);
                    hidden.push_back(child);
                }
            }
        }
    }

    rt->beginWithClear(0.f, 0.f, 0.f, 1.f);
    kmGLPushMatrix();
    kmGLScalef(s, s, 1.f);
    scene->visit();
    kmGLPopMatrix();

    if (grid) {
        auto draw = CCDrawNode::create();
        for (int x = 0; x <= static_cast<int>(win.width); x += 10) {
            bool major = x % 50 == 0;
            draw->drawSegment({x * s, 0.f}, {x * s, win.height * s}, (major ? .55f : .3f) * k,
                              {1.f, 1.f, 1.f, major ? .35f : .12f});
        }
        for (int y = 0; y <= static_cast<int>(win.height); y += 10) {
            bool major = y % 50 == 0;
            draw->drawSegment({0.f, y * s}, {win.width * s, y * s}, (major ? .55f : .3f) * k,
                              {1.f, 1.f, 1.f, major ? .35f : .12f});
        }
        draw->visit();
        for (int x = 50; x < static_cast<int>(win.width); x += 50) {
            auto lbl = smallLabel(std::to_string(x), 12.f * k, {255, 255, 120});
            lbl->setAnchorPoint({.5f, 0.f});
            lbl->setPosition({x * s, 2.f * k});
            lbl->visit();
        }
        for (int y = 50; y < static_cast<int>(win.height); y += 50) {
            auto lbl = smallLabel(std::to_string(y), 12.f * k, {255, 255, 120});
            lbl->setAnchorPoint({0.f, .5f});
            lbl->setPosition({3.f * k, y * s});
            lbl->visit();
        }
    }
    if (!marks.empty()) {
        auto draw = CCDrawNode::create();
        for (auto const& [name, r] : marks) {
            float x0 = r.getMinX() * s, y0 = r.getMinY() * s, x1 = r.getMaxX() * s, y1 = r.getMaxY() * s;
            CCPoint verts[4] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
            draw->drawPolygon(verts, 4, {1.f, 0.f, 1.f, .12f}, 1.f * k, {1.f, .2f, 1.f, 1.f});
        }
        draw->visit();
        for (auto const& [name, r] : marks) {
            auto lbl = smallLabel(name, 12.f * k, {255, 140, 255});
            lbl->setAnchorPoint({0.f, 0.f});
            lbl->setPosition({r.getMinX() * s, r.getMaxY() * s + 1.f * k});
            lbl->visit();
        }
    }
    rt->end();
    for (auto h : hidden) h->setVisible(true);

    auto out = matjson::Value::object();
    std::string err;
    if (!encode(rt, out, err)) return error(err);
    out["screen_size"] = matjson::Value(std::vector<matjson::Value>{std::round(win.width * 10) / 10, std::round(win.height * 10) / 10});
    out["px_per_point"] = std::round(imgW / win.width * 1000) / 1000;
    return out;
}

} // namespace cgd::render
