// See hud.h.

#include "fastpaths.h"
#include "hud.h"
#include "screen3.h"
#include "pcloader.h"
#include "texmod.h"
#include "region.h"

#include "display.h"
#include "promptglyph.h"
#include "gl.h"
#include "gl_backend.h"
#include "render.h"
#include "shd.h"
#include "qolview.h"

#include <stb/stb_image_write.h>

#include <algorithm>
#include <limits>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#include <cfloat>
#include <cmath>
#include <cstdio>
#include "clock.h"
extern int g_iframeHarness;
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>

CHud g_hud;

namespace
{
constexpr float GS_BIAS = 524288.0f;            // 2^19: the float's low 16 bits are GS 12.4
constexpr float GS_ORIGIN = 786432.0f;          // 0x49400000, GS 0
constexpr float FRAME_OFX = 2048.0f - 256.0f;   // the frame is 512 pixels wide (shown as 640)
constexpr float FRAME_OFY = 2048.0f - 112.0f;   // the 2D draws in field lines (224): one line = two frame lines
constexpr float UI_KX = 0.8f;                   // 0x3F4CCCCD
constexpr float UI_KY = 7.0f / 15.0f;           // orig3 0x2666A0: 448 / 480 / 2 (Sly 2 5 / 11)

glm::vec2 ScreenFromGs(float tx, float ty)
{
    // GS pixel = (t - 2^19) mod 4096 (the 12.4 register keeps 16 bits), then the frame offset.
    // (not std::fmod: newlib's fmodf is a slow bit-by-bit loop and glibc's an x87 fprem loop. v - 4096 trunc(v / 4096) is
    // the same value: the scalings by a power of two are exact, and so is the difference of two floats of the same sign
    // within a factor of two of each other (Sterbenz); only an exact zero's sign may differ, which the offsets below do
    // not see)
    auto mod4096 = [](float v) { return v - 4096.0f * std::trunc(v * (1.0f / 4096.0f)); };
    const float gx = mod4096(tx - GS_BIAS), gy = mod4096(ty - GS_BIAS);
    return glm::vec2((gx - FRAME_OFX) * 1.25f, (gy - FRAME_OFY) * 2.0f);
}

// A polygon's vertices on the canvas (ScreenFromGs of the state's matrix) and their box. False when the GS's 4096-pixel
// wrap parts them (DrawSprite brings them together one by one).
bool FPlacePolygon(const SPOLY& poly, const HUDSTATE& st, std::vector<glm::vec2>& apos, glm::vec2& lo, glm::vec2& hi)
{
    const size_t c = poly.axy.size();
    apos.resize(c);
    lo = glm::vec2(std::numeric_limits<float>::max()), hi = -lo;
    size_t i = 0;
#if defined(__aarch64__)
    // (four vertices at a time, the same operations in the same order as ScreenFromGs: the same bits)
    const float32x4_t m0 = vdupq_n_f32(st.m[0]), m1 = vdupq_n_f32(st.m[1]), m4 = vdupq_n_f32(st.m[4]), m5 = vdupq_n_f32(st.m[5]);
    const float32x4_t m8 = vdupq_n_f32(st.m[8]), m9 = vdupq_n_f32(st.m[9]), bias = vdupq_n_f32(GS_BIAS), s16 = vdupq_n_f32(1.0f / 16.0f);
    const float32x4_t s4096 = vdupq_n_f32(1.0f / 4096.0f), n4096 = vdupq_n_f32(4096.0f);
    const auto mod4096 = [&](float32x4_t v) { return vsubq_f32(v, vmulq_f32(n4096, vrndq_f32(vmulq_f32(v, s4096)))); };
    float32x4_t xlo = vdupq_n_f32(lo.x), ylo = xlo, xhi = vdupq_n_f32(hi.x), yhi = xhi;
    for (; i + 4 <= c; i += 4)
    {
        const int16x4x2_t xy = vld2_s16(poly.axy[i].data());
        const float32x4_t x = vmulq_f32(vcvtq_f32_s32(vmovl_s16(xy.val[0])), s16), y = vmulq_f32(vcvtq_f32_s32(vmovl_s16(xy.val[1])), s16);
        const float32x4_t tx = vaddq_f32(vaddq_f32(vmulq_f32(m0, x), vmulq_f32(m4, y)), m8);
        const float32x4_t ty = vaddq_f32(vaddq_f32(vmulq_f32(m1, x), vmulq_f32(m5, y)), m9);
        float32x4x2_t pos;
        pos.val[0] = vmulq_n_f32(vsubq_f32(mod4096(vsubq_f32(tx, bias)), vdupq_n_f32(FRAME_OFX)), 1.25f);
        pos.val[1] = vmulq_n_f32(vsubq_f32(mod4096(vsubq_f32(ty, bias)), vdupq_n_f32(FRAME_OFY)), 2.0f);
        vst2q_f32(&apos[i].x, pos);
        xlo = vminq_f32(xlo, pos.val[0]), xhi = vmaxq_f32(xhi, pos.val[0]);
        ylo = vminq_f32(ylo, pos.val[1]), yhi = vmaxq_f32(yhi, pos.val[1]);
    }
    lo = glm::vec2(vminvq_f32(xlo), vminvq_f32(ylo)), hi = glm::vec2(vmaxvq_f32(xhi), vmaxvq_f32(yhi));
#endif
    for (; i < c; ++i)
    {
        const float x = poly.axy[i][0] / 16.0f, y = poly.axy[i][1] / 16.0f;
        apos[i] = ScreenFromGs(st.m[0] * x + st.m[4] * y + st.m[8], st.m[1] * x + st.m[5] * y + st.m[9]);
        lo = glm::min(lo, apos[i]), hi = glm::max(hi, apos[i]);
    }
    return hi.x - lo.x <= 2560.0f && hi.y - lo.y <= 4096.0f;
}

// (display.h fWideBackgrounds) a vertex on the 4:3 canvas's edge moved to the window's edge
glm::vec2 WidenToPicture(glm::vec2 p)
{
    static const bool s_fOff = [] { const char* sz = std::getenv("SLY2N_WIDEBG"); return sz && sz[0] == '0'; }();
    if (!g_display.fWideBackgrounds || s_fOff) return p;
    const glm::vec2 s = g_display.uiScale;
    constexpr float eps = 0.5f;
    // (only where the window reaches past the canvas: a 4:3 picture is unchanged)
    if (s.x < 1.0f)
    {
        if (p.x <= eps) p.x = 320.0f - 320.0f / s.x;
        else if (p.x >= 640.0f - eps) p.x = 320.0f + 320.0f / s.x;
    }
    if (s.y < 1.0f)
    {
        if (p.y <= eps) p.y = 224.0f - 224.0f / s.y;
        else if (p.y >= 448.0f - eps) p.y = 224.0f + 224.0f / s.y;
    }
    return p;
}

// (display.h fWideBackgrounds, the binocucom frames) the canvas range the picture covers past the 4:3 canvas, or
// false when the picture is not wider / taller than the canvas or the option is off
bool FWideExtent(glm::vec2& lo, glm::vec2& hi)
{
    static const bool s_fOff = [] { const char* sz = std::getenv("SLY2N_WIDEBG"); return sz && sz[0] == '0'; }();
    const glm::vec2 s = g_display.uiScale;
    if (!g_display.fWideBackgrounds || s_fOff || (s.x >= 1.0f && s.y >= 1.0f)) return false;
    lo = glm::vec2(320.0f - 320.0f / s.x, 224.0f - 224.0f / s.y);
    hi = glm::vec2(320.0f + 320.0f / s.x, 224.0f + 224.0f / s.y);
    return true;
}


glm::vec4 Rgba(uint32_t u) { return glm::vec4(float(u & 0xFF), float((u >> 8) & 0xFF), float((u >> 16) & 0xFF), float(u >> 24)); }

GLuint s_vao = 0, s_vbo = 0;
}  // namespace

void CHud::Begin()
{
    m_aquad.clear();
    m_fBreakBatch = false;
    m_atri.clear();
    m_aline.clear();
    m_abatch.clear();
    m_mode = 0;
    ctri = cline = csprite = 0;
}

void CHud::SetMode(int mode)
{
    CloseBatch();
    m_mode = mode;
}


// (band2p, hud.h) the two-player HUD band in one player's view
bool CHud::FBoxQuad2p(const std::vector<VTX>& av, glm::vec4* prect) const
{
    if (av.size() != 4) return false;
    glm::vec2 lo = av[0].pos, hi = av[0].pos;
    for (const VTX& v : av) { lo = glm::min(lo, v.pos); hi = glm::max(hi, v.pos); }
    if (hi.x - lo.x < 300.0f || hi.y - lo.y < 150.0f || hi.y - lo.y > 240.0f) return false;
    for (const VTX& v : av)   // (axis-aligned: every corner on the bounding box's corners)
        if ((std::abs(v.pos.x - lo.x) > 0.6f && std::abs(v.pos.x - hi.x) > 0.6f) || (std::abs(v.pos.y - lo.y) > 0.6f && std::abs(v.pos.y - hi.y) > 0.6f))
            return false;
    *prect = glm::vec4(lo, hi);
    return true;
}

void CHud::Stretch2p(std::vector<VTX>& av, const glm::vec4& rect) const
{
    const glm::vec2 c(0.5f * (rect.x + rect.z), 0.5f * (rect.y + rect.w));
    for (VTX& v : av)
    {
        v.pos.x += v.pos.x < c.x ? -band2p.ex : band2p.ex;
        v.pos.y += v.pos.y < c.y ? -band2p.ey : band2p.ey;
    }
}

CHud::ADJ2P CHud::Adj2p(glm::vec2 lo, glm::vec2 hi)
{
    ADJ2P a;
    constexpr float yMid = 224.0f, eps = 2.0f;
    if (lo.y < yMid - eps && hi.y > yMid + eps && hi.y - lo.y > 300.0f) return a;   // (a backdrop over both bands: as it is)
    const int band = 0.5f * (lo.y + hi.y) < yMid ? 0 : 1;
    if (band != band2p.band) { a.fSkip = true; return a; }
    const BOX2P& b = abox2p[band];
    if (oidObj != -1 && oidObj != b.oid)
    {
        // the object's extent in this band (the last drawn frame's, when known)
        OBJBOX2P& o = m_mpobj2p[oidObj * 8 + band2p.iview];
        if (o.frame[band] != iframe2p)
        {
            o.prev[band] = o.a[band], o.framePrev[band] = o.frame[band];
            o.a[band] = glm::vec4(lo, hi), o.frame[band] = iframe2p;
        }
        else o.a[band] = glm::vec4(glm::min(glm::vec2(o.a[band]), lo), glm::max(glm::vec2(o.a[band].z, o.a[band].w), hi));
        if (o.framePrev[band] == iframe2p - 1) lo = glm::vec2(o.prev[band]), hi = glm::vec2(o.prev[band].z, o.prev[band].w);
    }
    const bool fBox = b.frame >= iframe2p - 1;
    const glm::vec4 r = fBox ? b.hole : glm::vec4(0.0f);
    const glm::vec2 c = 0.5f * (lo + hi);
    // the side of the band the box leaves free (the portrait panel's): the box on the left half -> the panel on the right
    float side = fBox ? (0.5f * (r.x + r.z) < 320.0f ? 1.0f : -1.0f) : (band == 0 ? 1.0f : -1.0f);
    // (no box: a piece well on the other side of the band goes to that side's edge; the centred ones keep the band's side)
    if (!fBox && std::fabs(c.x - 320.0f) > 160.0f) side = c.x < 320.0f ? -1.0f : 1.0f;
    if (fBox && oidObj != b.oid && c.x >= r.x && c.x <= r.z && c.y >= r.y && c.y <= r.w)
    {
        // a piece inside the box (a gauge): with its nearest corner
        a.d.x = c.x < 0.5f * (r.x + r.z) ? -band2p.ex : band2p.ex;
        a.d.y = c.y < 0.5f * (r.y + r.w) ? -band2p.ey : band2p.ey;
        return a;
    }
    a.d.x = side * band2p.ex;
    return a;
}

void CHud::DrawSprite(const SELEM& elem, const HUDSTATE& st)
{
    if (elem.kind != SELEMK_Sprite) return;
    // (band2p) the element's place: its polygons but the backdrops over both bands and the view boxes
    ADJ2P adj2p;
    bool fPerPoly2p = false;
    // (fBoard2pObj: the two-player board split between the centre pass (its banner) and the band passes (the scores))
    const bool fBoardSplit2p = fBoard2pObj && (band2p.f || fCenter2p);
    if (fBoardSplit2p)
    {
        // (by the whole element: a score's glyph has pieces inside the strip)
        glm::vec2 l(1e9f), h(-1e9f);
        for (const SPOLY& poly : elem.apoly)
            for (const auto& xy : poly.axy)
            {
                const float x = xy[0] / 16.0f, y = xy[1] / 16.0f;
                const glm::vec2 p = ScreenFromGs(st.m[0] * x + st.m[4] * y + st.m[8], st.m[1] * x + st.m[5] * y + st.m[9]);
                l = glm::min(l, p), h = glm::max(h, p);
            }
        if (l.x <= h.x && FBanner2p(l, h) == band2p.f) return;   // (the band pass: not the banner; the centre pass: only it)
    }
    if (band2p.f)
    {
        if (m_iGroup2p == 2) adj2p = m_adjGroup2p;
        else
        {
            glm::vec2 lo(1e9f), hi(-1e9f);
            std::vector<VTX> av;
            for (const SPOLY& poly : elem.apoly)
            {
                av.clear();
                for (const auto& xy : poly.axy)
                {
                    const float x = xy[0] / 16.0f, y = xy[1] / 16.0f;
                    av.push_back({ScreenFromGs(st.m[0] * x + st.m[4] * y + st.m[8], st.m[1] * x + st.m[5] * y + st.m[9]), glm::vec4(0.0f), 0.0f});
                }
                if (av.empty()) continue;
                glm::vec2 l = av[0].pos, h = av[0].pos;
                for (const VTX& v : av) { l = glm::min(l, v.pos); h = glm::max(h, v.pos); }
                glm::vec4 rect;
                if (FBoxQuad2p(av, &rect) || (l.y < 222.0f && h.y > 226.0f && h.y - l.y > 300.0f)) continue;
                lo = glm::min(lo, l);
                hi = glm::max(hi, h);
            }
            if (lo.x <= hi.x)
            {
                // (the rest over both bands: each polygon by itself)
                if (lo.y < 222.0f && hi.y > 226.0f && m_iGroup2p == 0) fPerPoly2p = true;
                else adj2p = Adj2p(lo, hi);
            }
            if (m_iGroup2p == 1) { m_adjGroup2p = adj2p; m_iGroup2p = 2; }
        }
        if (adj2p.fSkip) return;
    }
    ++csprite;
    if (m_abatch.empty() || m_abatch.back().mode != m_mode || m_fBreakBatch)
        { m_abatch.push_back({m_mode, m_atri.size(), 0, m_aline.size(), 0}); m_fBreakBatch = false; }
    int cvtxLeft = st.cvtxReveal;
    // (the polygons well inside the canvas, nearly all of a text's or a frame's: nothing below changes a vertex of theirs)
    static const bool s_fDebug = std::getenv("SLY2N_HUDPOS") || std::getenv("SLY2_HUDCENTERDBG") || std::getenv("SLY2N_SPANDBG") || std::getenv("SLY2N_HUDEDGEDBG") || std::getenv("SLY3_HUDPOLYS");
    const bool fPlain = !s_fDebug && g_gl.renderWidth > 0 && g_gl.renderHeight > 0 && !band2p.f;
    const glm::vec2 pxThin(640.0f / (float(std::max(g_gl.renderWidth, 1)) * g_display.uiScale.x), 448.0f / (float(std::max(g_gl.renderHeight, 1)) * g_display.uiScale.y));
    for (const SPOLY& poly : elem.apoly)
    {
#if SLY2_FASTPATHS
        if (&poly + 3 < elem.apoly.data() + elem.apoly.size()) __builtin_prefetch((&poly + 3)->axy.data());
#endif
        // colour = clamp(rgba x scale + offset) (P_K21; 0x2160D8 for text)
        glm::vec4 c = glm::clamp(Rgba(poly.rgba) * st.scale + st.offset, glm::vec4(0.0f), glm::vec4(255.0f));
        c = glm::floor(c);
        const float z = (float(poly.control) * 100.0f + st.depth) / 16777216.0f;
        static std::vector<glm::vec2> s_apos;
        glm::vec2 loPoly, hiPoly;
        if (fPlain && poly.primitive != 3 && poly.axy.size() >= 3 && FPlacePolygon(poly, st, s_apos, loPoly, hiPoly) && loPoly.x > 2.0f && loPoly.y > 2.0f &&
            hiPoly.x < 638.0f && hiPoly.y < 446.0f &&
            !(poly.primitive == 2 && s_apos.size() == 4 && (hiPoly.x - loPoly.x < pxThin.x || hiPoly.y - loPoly.y < pxThin.y)))
        {
            const size_t n = std::min<size_t>(s_apos.size(), size_t(std::max(cvtxLeft, 0)));
            cvtxLeft -= int(s_apos.size());
            if (n < 3) continue;
            const size_t ivtx = m_atri.size();
            m_atri.resize(ivtx + 3 * (n - 2));
            VTX* pvtx = m_atri.data() + ivtx;
            for (size_t i = 2; i < n; ++i)
            {
                if (poly.fVertexBytes && (poly.ab[i] & 0x80)) continue;
                pvtx[0].pos = s_apos[poly.primitive == 1 ? 0 : i - 2], pvtx[1].pos = s_apos[i - 1], pvtx[2].pos = s_apos[i];
                for (int k = 0; k < 3; ++k) pvtx[k].rgba = c, pvtx[k].z = z;
                pvtx += 3;
                ++ctri;
            }
            m_atri.resize(size_t(pvtx - m_atri.data()));
            continue;
        }
        // (one array for every polygon, kept, not one allocated per polygon; the HUD is drawn on the game thread only)
        static std::vector<VTX> s_av;
        std::vector<VTX>& av = s_av;
        av.clear();
        for (size_t i = 0; i < poly.axy.size(); ++i)
        {
            const float x = poly.axy[i][0] / 16.0f, y = poly.axy[i][1] / 16.0f;
            const float tx = st.m[0] * x + st.m[4] * y + st.m[8];
            const float ty = st.m[1] * x + st.m[5] * y + st.m[9];
            av.push_back({ScreenFromGs(tx, ty), c, z});
        }
        // one polygon stays on one side of the GS's 4096-pixel wrap: a vertex wrapped away from the first one (a
        // ticker glyph just at the wrap, e.g. Bentley's long lines scrolling in the HUD prompt 0x2F1) is taken back
        // by the wrap (4096 GS pixels: 5120 canvas units across, 8192 down). Per vertex it made one glyph a polygon
        // 4096 pixels wide that the ticker's mask cut into full-width bands over the text (R23)
        for (size_t i = 1; i < av.size(); ++i)
        {
            const glm::vec2 d = av[i].pos - av[0].pos;
            if (d.x > 2560.0f) av[i].pos.x -= 5120.0f;
            else if (d.x < -2560.0f) av[i].pos.x += 5120.0f;
            if (d.y > 4096.0f) av[i].pos.y -= 8192.0f;
            else if (d.y < -4096.0f) av[i].pos.y += 8192.0f;
        }
        if (band2p.f && !av.empty())
        {
            glm::vec4 rect;
            glm::vec2 l = av[0].pos, h = av[0].pos;
            for (const VTX& v : av) { l = glm::min(l, v.pos); h = glm::max(h, v.pos); }
            if (FBoxQuad2p(av, &rect))
            {
                // the view box: its hole (the smallest one of the band) recorded, then widened to the view's edges
                const int band = 0.5f * (rect.y + rect.w) < 224.0f ? 0 : 1;
                if (band != band2p.band) continue;
                BOX2P& b = abox2p[band];
                const float area = (rect.z - rect.x) * (rect.w - rect.y);
                if (b.frame != iframe2p || area < b.area) b.hole = rect, b.area = area, b.oid = oidObj;
                b.frame = iframe2p;
                Stretch2p(av, rect);
            }
            else if (!(l.y < 222.0f && h.y > 226.0f && h.y - l.y > 300.0f))
            {
                const ADJ2P a = fPerPoly2p ? Adj2p(l, h) : adj2p;
                if (a.fSkip) continue;
                for (VTX& v : av) v.pos += a.d;
            }
        }
        // (display.h fWideBackgrounds) a polygon spanning the whole canvas's width or height is a full-screen
        // background (the pause backdrop, the cut scenes' bars, the binocucom's surround): its edge vertices go to
        // the window's edges; pictures that only touch an edge keep the 4:3 canvas
        if (!av.empty())
        {
            glm::vec2 lo = av[0].pos, hi = av[0].pos;
            for (const VTX& v : av) { lo = glm::min(lo, v.pos); hi = glm::max(hi, v.pos); }
            constexpr float eps = 0.5f;
            const bool fSpan = (lo.x <= eps && hi.x >= 640.0f - eps) || (lo.y <= eps && hi.y >= 448.0f - eps);
            const bool fEdge = lo.x <= eps || hi.x >= 640.0f - eps || lo.y <= eps || hi.y >= 448.0f - eps;
            // (the binocucom frames keep their 4:3 shape and continue flat past the canvas instead
            // (ExtendEdgeTriangle / ExtendEdgeLine): moving their edge vertices stretched the frame's end segments)
            if (static const bool s_fSpanDbg = std::getenv("SLY2N_SPANDBG") != nullptr; s_fSpanDbg && fSpan)
            {
                std::printf("span poly prim %d cv %zu rgba %08X:", poly.primitive, av.size(), poly.rgba);
                for (const VTX& v : av) std::printf(" (%.1f %.1f)", v.pos.x, v.pos.y);
                std::printf("\n");
            }
            // (the wipe's Sly mask: its strips overshoot the canvas when it grows; only its rectangles (the black
            // backdrop) are widened, the mask keeps its shape)
            if (fSpan && !fWideEdgesObj && !(fWideRectsOnlyObj && av.size() > 5))
                for (VTX& v : av) v.pos = WidenToPicture(v.pos);
        }
        // a hair-thin bar (a 4-vertex strip less than one output pixel across, e.g. the recon view's crosshair, 0.3 canvas
        // units wide) still covers a pixel column / row, as the GS draws it at 512 x 448: widened to one output pixel
        if (poly.primitive == 2 && av.size() == 4 && g_gl.renderWidth > 0 && g_gl.renderHeight > 0)
        {
            glm::vec2 lo = av[0].pos, hi = av[0].pos;
            for (const VTX& v : av) { lo = glm::min(lo, v.pos); hi = glm::max(hi, v.pos); }
            const glm::vec2 px(640.0f / (float(g_gl.renderWidth) * g_display.uiScale.x), 448.0f / (float(g_gl.renderHeight) * g_display.uiScale.y));
            for (int k = 0; k < 2; ++k)
                if (hi[k] - lo[k] < px[k] && hi[1 - k] - lo[1 - k] > 2.0f * px[1 - k])
                {
                    const float c = 0.5f * (lo[k] + hi[k]);
                    for (VTX& v : av) v.pos[k] = v.pos[k] < c ? c - 0.5f * px[k] : c + 0.5f * px[k];
                }
        }
        if (static const bool s_fPos = std::getenv("SLY2N_HUDPOS") != nullptr; s_fPos && !av.empty())
        {
            glm::vec2 lo = av[0].pos, hi = av[0].pos;
            for (const VTX& v : av) { lo = glm::min(lo, v.pos); hi = glm::max(hi, v.pos); }
            if (hi.x < 200.0f && hi.y < 100.0f)
                std::printf("hudpos rgba %08X c %.0f %.0f %.0f %.0f x %.2f..%.2f y %.2f..%.2f (gs x %.2f..%.2f y %.2f..%.2f)\n", poly.rgba, c.r, c.g, c.b, c.a, lo.x, hi.x, lo.y, hi.y,
                            lo.x / 1.25f, hi.x / 1.25f, lo.y / 2.0f, hi.y / 2.0f);
        }
        if (static const bool s_fEdgeDbg = std::getenv("SLY2N_HUDEDGEDBG") != nullptr; s_fEdgeDbg && fWideEdgesObj && !av.empty())
        {
            glm::vec2 lo = av[0].pos, hi = av[0].pos;
            for (const VTX& v : av) { lo = glm::min(lo, v.pos); hi = glm::max(hi, v.pos); }
            if (lo.x <= 0.5f || hi.x >= 639.5f)
            {
                std::printf("edge poly prim %d vb %d cv %zu rgba %08X:", poly.primitive, poly.fVertexBytes, av.size(), poly.rgba);
                for (size_t i = 0; i < av.size(); ++i) std::printf(" (%.1f %.1f%s)", av[i].pos.x, av[i].pos.y, poly.fVertexBytes && (poly.ab[i] & 0x80) ? "*" : "");
                std::printf("\n");
            }
        }
        if (static const bool s_fCenterDbg = std::getenv("SLY2_HUDCENTERDBG") != nullptr; s_fCenterDbg && fWideEdgesObj && !av.empty() && glm::distance(av[0].pos, glm::vec2(320.0f, 224.0f)) < 40.0f)
        {
            std::printf("centre poly prim %d ctl %d vb %d cv %zu rgba %08X:", poly.primitive, poly.control, poly.fVertexBytes, av.size(), poly.rgba);
            for (size_t i = 0; i < av.size(); ++i) std::printf(" (%.1f %.1f b%02X)", av[i].pos.x, av[i].pos.y, poly.ab[i]);
            std::printf("\n");
        }
        if (static const int s_oidPolys = std::getenv("SLY3_HUDPOLYS") ? std::atoi(std::getenv("SLY3_HUDPOLYS")) : -2; (s_oidPolys == oidObj || s_oidPolys == -1) && !av.empty())
        {
            std::printf("hudpoly %d [band %d f %d centre %d] e%u prim %d ctl %d rgba %08X c %.0f %.0f %.0f %.0f off %.0f %.0f %.0f sc %.2f %.2f %.2f mode %d nv %zu:", oidObj, band2p.f ? band2p.band : -1, int(band2p.f), int(fCenter2p), elem.idx, poly.primitive, poly.control, poly.rgba, c.r, c.g, c.b, c.a, st.offset.r, st.offset.g, st.offset.b, st.scale.r, st.scale.g, st.scale.b, m_mode, av.size());
            for (const VTX& v : av) std::printf(" (%.1f %.1f)", v.pos.x, v.pos.y);
            std::printf("\n");
        }
        const size_t n = std::min<size_t>(av.size(), size_t(std::max(cvtxLeft, 0)));
        cvtxLeft -= int(av.size());
        for (size_t i = 0; i < n; ++i)
        {
            // the vertex byte's bit 7: no kick (the vertex still advances the fan / strip)
            if (poly.fVertexBytes && (poly.ab[i] & 0x80)) continue;
            if (poly.primitive == 3)
            {
                if (i)
                {
                    VTX a = av[i - 1], b = av[i];
                    if (fClipCanvasObj && !FClipLineToCanvas(a, b)) continue;
                    // (a binocucom frame's segment wholly past the canvas, e.g. Murray's surround outline at x -41 /
                    // 683: never on screen in the original; on a wide picture it showed as a seam in the surround)
                    static const bool s_fSeamOff = [] { const char* sz = std::getenv("SLY2N_BINOCSEAMFIX"); return sz && sz[0] == '0'; }();
                    if (fWideEdgesObj && !s_fSeamOff && g_display.uiScale.x < 1.0f &&
                        ((a.pos.x < -2.0f && b.pos.x < -2.0f) || (a.pos.x > 642.0f && b.pos.x > 642.0f)))
                        continue;
                    m_aline.push_back(a); m_aline.push_back(b); ++cline;
                }
                if (fWideEdgesObj) ExtendEdgeLine(av[i]);
            }
            else if (i >= 2)
            {
                const VTX& va = poly.primitive == 1 ? av[0] : av[i - 2];
                if (fClipCanvasObj && FClipTriangleToCanvas(va, av[i - 1], av[i])) continue;
                m_atri.push_back(va);
                m_atri.push_back(av[i - 1]);
                m_atri.push_back(av[i]);
                ++ctri;
                if (fWideEdgesObj) ExtendEdgeTriangle(m_atri[m_atri.size() - 3], m_atri[m_atri.size() - 2], m_atri[m_atri.size() - 1]);
            }
        }
    }
}

// (QoL, display.h fWideBackgrounds) the binocucom frames (0x35F..0x361) on a picture wider (or taller) than 4:3: the
// frame keeps its 4:3 shape and place (the talking-head windows stay with the subtitle box, as in the original);
// a triangle with an edge on the canvas's border continues flat to the picture's border (a quad of that edge's two
// vertices moved out across), so the bands, the surround and the scan lines run on straight at any width. A 4:3
// picture is unchanged. (This replaces the earlier edge-vertex move, which stretched the frame's end segments into
// long tapers.)
void CHud::ExtendEdgeTriangle(VTX a, VTX b, VTX c)
{
    glm::vec2 lo, hi;
    if (!FWideExtent(lo, hi)) return;
    // (the frames overshoot the canvas a little (to -9.7 / 652) or stop just short of it (1.6 / 639.5))
    constexpr float tol = 2.0f;
    // (nearly every triangle of a frame: no two of its vertices on one border, so nothing to extend)
    const auto fTwo = [&](int k, float edge1) {
        const int n0 = (a.pos[k] <= tol) + (b.pos[k] <= tol) + (c.pos[k] <= tol);
        const int n1 = (a.pos[k] >= edge1 - tol) + (b.pos[k] >= edge1 - tol) + (c.pos[k] >= edge1 - tol);
        return n0 >= 2 || n1 >= 2;
    };
    if (!fTwo(0, 640.0f) && !fTwo(1, 448.0f)) return;
    const VTX av[3] = {a, b, c};
    for (int k = 0; k < 2; ++k)   // x, then y
    {
        if (k == 0 ? lo.x >= 0.0f : lo.y >= 0.0f) continue;
        const float edge1 = k == 0 ? 640.0f : 448.0f;
        for (int side = 0; side < 2; ++side)
        {
            const float to = side ? hi[k] : lo[k];
            int ai[3], n = 0;
            for (int i = 0; i < 3; ++i)
                if (side ? av[i].pos[k] >= edge1 - tol : av[i].pos[k] <= tol) ai[n++] = i;
            if (n < 2) continue;
            // (all three at the edge: the pair that spans the most across)
            int i0 = ai[0], i1 = ai[1];
            if (n == 3)
            {
                float best = -1.0f;
                for (int u = 0; u < 3; ++u)
                    for (int v = u + 1; v < 3; ++v)
                        if (const float d = std::fabs(av[u].pos[1 - k] - av[v].pos[1 - k]); d > best) { best = d; i0 = u; i1 = v; }
            }
            const VTX p = av[i0], q = av[i1];
            if (std::fabs(p.pos[1 - k] - q.pos[1 - k]) <= 1e-3f) continue;
            VTX p2 = p, q2 = q;
            p2.pos[k] = to;
            q2.pos[k] = to;
            m_atri.insert(m_atri.end(), {p, q, p2, p2, q, q2});
            ctri += 2;
        }
    }
}

// (QoL, the episode menu on a picture wider than 4:3) a triangle reaching past the 4:3 canvas's left / right border
// is cut at it (its pictures overshoot the canvas unevenly: the original only ever shows the 4:3 part). Returns true
// when it handled the triangle (pushed its clipped pieces, or nothing); false: inside, the caller pushes it.
bool CHud::FClipTriangleToCanvas(const VTX& a, const VTX& b, const VTX& c)
{
    if (g_display.uiScale.x >= 1.0f) return false;
    auto inside = [](const VTX& v, int side) { return side ? v.pos.x <= 640.0f : v.pos.x >= 0.0f; };
    if (inside(a, 0) && inside(b, 0) && inside(c, 0) && inside(a, 1) && inside(b, 1) && inside(c, 1)) return false;
    std::vector<VTX> apoly = {a, b, c}, anext;
    for (int side = 0; side < 2 && !apoly.empty(); ++side)
    {
        const float xEdge = side ? 640.0f : 0.0f;
        anext.clear();
        for (size_t i = 0; i < apoly.size(); ++i)
        {
            const VTX& p = apoly[i];
            const VTX& q = apoly[(i + 1) % apoly.size()];
            const bool fp = inside(p, side), fq = inside(q, side);
            if (fp) anext.push_back(p);
            if (fp != fq)
            {
                const float u = (xEdge - p.pos.x) / (q.pos.x - p.pos.x);
                VTX r = p;
                r.pos = glm::mix(p.pos, q.pos, u);
                r.pos.x = xEdge;
                r.rgba = glm::mix(p.rgba, q.rgba, u);
                r.z = p.z + (q.z - p.z) * u;
                r.uv = glm::mix(p.uv, q.uv, u);
                anext.push_back(r);
            }
        }
        apoly.swap(anext);
    }
    for (size_t i = 2; i < apoly.size(); ++i)
    {
        m_atri.push_back(apoly[0]);
        m_atri.push_back(apoly[i - 1]);
        m_atri.push_back(apoly[i]);
        ++ctri;
    }
    return true;
}

// (the episode menu's lines, as FClipTriangleToCanvas) false: wholly outside
bool CHud::FClipLineToCanvas(VTX& a, VTX& b)
{
    if (g_display.uiScale.x >= 1.0f) return true;
    for (int side = 0; side < 2; ++side)
    {
        const float xEdge = side ? 640.0f : 0.0f;
        auto inside = [&](const VTX& v) { return side ? v.pos.x <= xEdge : v.pos.x >= xEdge; };
        const bool fa = inside(a), fb = inside(b);
        if (!fa && !fb) return false;
        if (fa != fb)
        {
            VTX& o = fa ? b : a;
            const VTX& in = fa ? a : b;
            const float u = (xEdge - in.pos.x) / (o.pos.x - in.pos.x);
            o.pos = glm::mix(in.pos, o.pos, u);
            o.pos.x = xEdge;
            o.rgba = glm::mix(in.rgba, o.rgba, u);
        }
    }
    return true;
}

// The same for a line's vertex on the canvas's border: a straight segment out to the picture's border.
void CHud::ExtendEdgeLine(VTX v)
{
    glm::vec2 lo, hi;
    if (!FWideExtent(lo, hi)) return;
    constexpr float tol = 2.0f;
    for (int k = 0; k < 2; ++k)
    {
        if (k == 0 ? lo.x >= 0.0f : lo.y >= 0.0f) continue;
        const float edge1 = k == 0 ? 640.0f : 448.0f;
        VTX w = v;
        if (v.pos[k] <= tol) w.pos[k] = lo[k];
        else if (v.pos[k] >= edge1 - tol) w.pos[k] = hi[k];
        else continue;
        m_aline.push_back(v);
        m_aline.push_back(w);
        ++cline;
    }
}

// orig: 0x002177E0 (kind 7: the piece's texture (0x2155C0: TEX0 of the shader draw record with the element's
// id, 0x1EC880; TEX1 0x60, CLAMP 5) and the element's GIF sprite through P_K21 0x650: STQ (0,1) (1,1) (0,0) (1,0)
// at the rect's corners, RGBA 0x80808080, ALPHA 0x44)
int (*g_pfnQuadShaderAlias)(int idTexture) = nullptr;
bool (*g_pfnQuadXf)(int idTexture, float a[6]) = nullptr;
bool (*g_pfnHudPiece3)(int oidObj, int ielem, const SELEM& el, const HUDSTATE& st) = nullptr;
void CHud::DrawQuad(const SELEM& elem, const HUDSTATE& st)
{
    if (elem.kind != SELEMK_Quad) return;
    const SHD* pshd = PshdPcKeptOfCopy(PloScreenDrawing3(),elem.idTexture);
    // (Sly 3: any shader of the id; Sly 2 only flag 0x40. The last one loaded: a streamed group's shaders (0x16F2B0, e.g.
    // the episode chooser's list pictures 0x649..0x64E of dvd_menu) come after the world's placeholder of the same id)
    for (auto it = g_shds.ashd.rbegin(); !pshd&&it != g_shds.ashd.rend(); ++it)
        if ((*it)->id == elem.idTexture) { pshd = it->get(); break; }
    // (Sly 3, dvd_menu: the list pages' picture slots 0x649..0x64E have no shader of their own; the chosen row's streamed
    // picture stands in: epmenu3.cpp IdQuadShaderAlias3)
    if (!pshd && [] { static const bool f = std::getenv("SLY2_QUADDBG") != nullptr; return f; }())
        std::printf("quad 0x%X: no shader (alias %d)\n", elem.idTexture, g_pfnQuadShaderAlias ? g_pfnQuadShaderAlias(elem.idTexture) : -1);
    if (!pshd && g_pfnQuadShaderAlias)
        if (const int idAlias = g_pfnQuadShaderAlias(elem.idTexture); idAlias != -1)
            for (auto it = g_shds.ashd.rbegin(); it != g_shds.ashd.rend(); ++it)
                if ((*it)->id == idAlias) { pshd = it->get(); break; }
    // (PC, copsmap3.h: a screen object copied from a kept world draws its pictures with that world's shaders)
    if (!pshd) pshd = PshdPcKeptOfCopy(PloScreenDrawing3(), elem.idTexture);
    if (!pshd) return;
    if ([] { static const bool f = std::getenv("SLY2_QUADDBG") != nullptr; return f; }())
    {
        const TEXSEL sel = TexselFromShd(pshd, 0, 0);
        for (int tp = 0; tp < 2; ++tp)
        {
            const TEXSEL s2 = TexselFromShd(pshd, 0, tp);
            std::vector<uint8_t> rgba; std::string err;
            if (FDecodeTexture(s2.pbmp, s2.pclut, rgba, err))
            {
                long sum[4] = {};
                for (size_t k = 0; k < rgba.size(); ++k) sum[k % 4] += rgba[k];
                const long n = long(rgba.size() / 4);
                std::printf("  pass %d mean rgba %ld %ld %ld %ld\n", tp, sum[0] / n, sum[1] / n, sum[2] / n, sum[3] / n);
                // (SLY2N_QUADDUMP=dir: the decoded pass as dir/quad_<id>_<pass>.png)
                if (const char* szDir = std::getenv("SLY2N_QUADDUMP"); szDir && s2.pbmp)
                    stbi_write_png((std::string(szDir) + "/quad_" + std::to_string(pshd->id) + "_" + std::to_string(tp) + ".png").c_str(),
                                   s2.pbmp->dx, s2.pbmp->dy, 4, rgba.data(), s2.pbmp->dx * 4);
            }
            else std::printf("  pass %d: %s\n", tp, err.c_str());
        }
        std::printf("quad shd 0x%X kind %d tex %zu bmp %p %dx%d psm 0x%X texk %d clut %p n %d\n", pshd->id, pshd->shdk, pshd->atex.size(),
                    (void*)sel.pbmp, sel.pbmp ? sel.pbmp->dx : 0, sel.pbmp ? sel.pbmp->dy : 0, sel.pbmp ? sel.pbmp->psm : 0,
                    sel.pbmp ? sel.pbmp->texk : 0, (void*)sel.pclut, sel.pclut ? sel.pclut->ccolor : 0);
    }
    QUAD q;
    q.tex = GlTextureOfShd(pshd, 0);
    // the sprite's own RGBA (0x80808080: the texture as is); the draw state's alpha fades it
    const glm::vec4 c(128.0f, 128.0f, 128.0f, 128.0f * std::clamp(st.scale.a, 0.0f, 1.0f));
    if ([] { static const bool f = std::getenv("SLY2_QUADDBG") != nullptr; return f; }()) std::printf("  state offset %.1f %.1f %.1f %.1f scale %.2f %.2f %.2f %.2f\n", st.offset.r, st.offset.g, st.offset.b, st.offset.a, st.scale.r, st.scale.g, st.scale.b, st.scale.a);
    const float z = st.depth / 16777216.0f;
    auto pt = [&](float x, float y) {
        x /= 16.0f; y /= 16.0f;
        return ScreenFromGs(st.m[0] * x + st.m[4] * y + st.m[8], st.m[1] * x + st.m[5] * y + st.m[9]);
    };
    glm::vec2 p00 = pt(elem.x0, elem.y0), p10 = pt(elem.x1, elem.y0), p01 = pt(elem.x0, elem.y1), p11 = pt(elem.x1, elem.y1);
    // (Sly 3: the episode chooser's gallery picture zoomed / panned, in 640 x 480 canvas units: y x 480 / 448 here)
    if (float axf[6]; g_pfnQuadXf && g_pfnQuadXf(elem.idTexture, axf))
        for (glm::vec2* pp : {&p00, &p10, &p01, &p11})
        {
            const float x = pp->x, y = pp->y * (480.0f / 448.0f);
            *pp = glm::vec2(axf[0] * x + axf[2] * y + axf[4], (axf[1] * x + axf[3] * y + axf[5]) * (448.0f / 480.0f));
        }
    if (band2p.f)
    {
        ADJ2P a = m_iGroup2p == 2 ? m_adjGroup2p : Adj2p(glm::min(glm::min(p00, p10), glm::min(p01, p11)), glm::max(glm::max(p00, p10), glm::max(p01, p11)));
        if (m_iGroup2p == 1) { m_adjGroup2p = a; m_iGroup2p = 2; }
        if (a.fSkip) return;
        p00 += a.d, p10 += a.d, p01 += a.d, p11 += a.d;
    }
    // (QoL, qolview.h) the front end's logo: the launcher's high-quality one over the old one's body
    {
        // (the quad's displayed aspect: a canvas unit is 1 wide by 640 / 448 x 3 / 4 tall)
        const float dxq = glm::length(p10 - p00), dyq = glm::length(p01 - p00) * (640.0f / 448.0f) * (3.0f / 4.0f);
        float arect[4] = {dyq > 0.0f ? dxq / dyq : 1.0f, 0, 0, 0};
        if (const unsigned texHq = GlTexLogoOverride(pshd, arect))
        {
            auto at = [&](float u, float v) { return glm::mix(glm::mix(p00, p10, u), glm::mix(p01, p11, u), v); };
            const glm::vec2 a = at(arect[0], arect[1]), b = at(arect[2], arect[1]), d = at(arect[0], arect[3]), e = at(arect[2], arect[3]);
            p00 = a; p10 = b; p01 = d; p11 = e;
            q.tex = texHq;
            q.fMip = true;
        }
    }
    q.av = {{p00, c, z, {0, 1}}, {p10, c, z, {1, 1}}, {p01, c, z, {0, 0}}, {p01, c, z, {0, 0}}, {p10, c, z, {1, 1}}, {p11, c, z, {1, 0}}};
    if ([] { static const bool f = std::getenv("SLY2_QUADDBG") != nullptr; return f; }())
        std::printf("  quad 0x%X at (%.1f %.1f) (%.1f %.1f) (%.1f %.1f) (%.1f %.1f) elem %d %d %d %d\n", pshd->id, p00.x, p00.y, p10.x, p10.y, p01.x, p01.y,
                    p11.x, p11.y, elem.x0, elem.y0, elem.x1, elem.y1);
    q.mode = m_mode;
    CloseBatch();
    q.ibatch = m_abatch.size();   // drawn before the batches that follow it (the original's draw order)
    m_fBreakBatch = true;
    m_aquad.push_back(q);
}

void CHud::DrawTexQuad(unsigned tex, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
                       glm::vec4 rgba, float z, bool fOnce)
{
    if (!tex) return;
    if (band2p.f)
    {
        ADJ2P a = m_iGroup2p == 2 ? m_adjGroup2p : Adj2p(glm::vec2(std::min(x0, x1), std::min(y0, y1)), glm::vec2(std::max(x0, x1), std::max(y0, y1)));
        if (m_iGroup2p == 1) { m_adjGroup2p = a; m_iGroup2p = 2; }
        if (a.fSkip) return;
        x0 += a.d.x, x1 += a.d.x, y0 += a.d.y, y1 += a.d.y;
    }
    QUAD q;
    q.tex = tex;
    // (the shader: texel x 255 x colour / 128, alpha / 128: a straight-alpha texel of 1 at colour 0x80 and alpha 0x40)
    const glm::vec4 c(rgba.r, rgba.g, rgba.b, rgba.a * 0.5f);
    const glm::vec2 p00(x0, y0), p10(x1, y0), p01(x0, y1), p11(x1, y1);
    q.av = {{p00, c, z, {u0, v1}}, {p10, c, z, {u1, v1}}, {p01, c, z, {u0, v0}}, {p01, c, z, {u0, v0}}, {p10, c, z, {u1, v1}}, {p11, c, z, {u1, v0}}};
    if (fOnce)
    {
        // the same icon at the same size within a third of its width: the later copy (drawn on top) is the one kept
        const float w = x1 - x0, h = y1 - y0;
        for (QUAD& o : m_aquad)
        {
            if (!o.fOnce || o.tex != tex || o.av.size() != 6 || o.av[0].uv != q.av[0].uv || o.av[5].uv != q.av[5].uv) continue;
            const glm::vec2 d = o.av[5].pos - o.av[0].pos;
            if (std::abs(d.x - w) > 0.01f * std::abs(w) || std::abs(d.y - h) > 0.01f * std::abs(h)) continue;
            if (glm::length(o.av[0].pos - p00) > std::abs(w) / 3.0f) continue;
            o.av = q.av;
            return;
        }
        q.fOnce = true;
    }
    q.mode = m_mode;
    q.fMip = true;
    q.fAlphaTest = true;  // Atlas padding must not write depth or stencil over adjacent artwork.
    CloseBatch();
    q.ibatch = m_abatch.size();
    m_fBreakBatch = true;
    m_aquad.push_back(q);
}

void CHud::DrawIconGlyph(const FONTBRX& icons, char ch, float cx, float cy, float h, float depth)
{
    const SELEM* pglyph = icons.PglyphFromCh(uint8_t(ch));
    if (!pglyph) return;
    HUDSTATE st;
    st.depth = depth;
    st.offset = glm::vec4(0.0f);
    st.m[0] = UI_KX;
    st.m[5] = UI_KY;
    st.m[8] = 2048.0f + GS_ORIGIN;
    st.m[9] = 2048.0f + GS_ORIGIN;
    glm::vec2 lo, hi;
    float z, a;
    if (!FGlyphBox(*pglyph, st, &lo, &hi, &z, &a) || hi.y - lo.y <= 0.0f) return;
    const float k = h / (hi.y - lo.y);
    st.m[0] *= k;
    st.m[5] *= k;
    FGlyphBox(*pglyph, st, &lo, &hi, &z, &a);
    // (screen pixels to GS units: x / 1.25, y / 2)
    st.m[8] += (cx - 0.5f * (lo.x + hi.x)) / 1.25f;
    st.m[9] += (cy - 0.5f * (lo.y + hi.y)) / 2.0f;
    const PROMPTGLYPH pg = PromptGlyphFor(ch);
    if (pg.kind == PROMPTGLYPH::Icon)
    {
        const float hx = 0.5f * h * (480.0f / 448.0f);
        DrawTexQuad(pg.tex, cx - hx, cy - 0.5f * h, cx + hx, cy + 0.5f * h, pg.u0, pg.v0, pg.u1, pg.v1,
                    glm::vec4(128.0f, 128.0f, 128.0f, a), z);
    }
    else if (pg.kind == PROMPTGLYPH::Glyph && icons.PglyphFromCh(uint8_t(pg.ch))) DrawSprite(*icons.PglyphFromCh(uint8_t(pg.ch)), st);
    else DrawSprite(*pglyph, st);
}

void CHud::DrawRing(float cx, float cy, float rOuter, float rInner, float u, glm::vec4 rgba, float z)
{
    u = std::clamp(u, 0.0f, 1.0f);
    if (u <= 0.0f) return;
    if (m_abatch.empty() || m_abatch.back().mode != m_mode || m_fBreakBatch)
        { m_abatch.push_back({m_mode, m_atri.size(), 0, m_aline.size(), 0}); m_fBreakBatch = false; }
    const float kx = 448.0f / 480.0f;   // (a canvas pixel is 480 / 448 as wide as high)
    const int cseg = std::max(2, int(std::ceil(64.0f * u)));
    auto pt = [&](float a, float r) { return glm::vec2(cx + std::sin(a) * r * kx, cy - std::cos(a) * r); };
    for (int i = 0; i < cseg; ++i)
    {
        const float a0 = 6.2831853f * u * float(i) / float(cseg), a1 = 6.2831853f * u * float(i + 1) / float(cseg);
        const VTX o0{pt(a0, rOuter), rgba, z}, o1{pt(a1, rOuter), rgba, z}, i0{pt(a0, rInner), rgba, z}, i1{pt(a1, rInner), rgba, z};
        m_atri.insert(m_atri.end(), {o0, o1, i0, i0, o1, i1});
        ctri += 2;
    }
}

bool CHud::FGlyphBox(const SELEM& glyph, const HUDSTATE& st, glm::vec2* plo, glm::vec2* phi, float* pz, float* pa)
{
    bool f = false;
    int controlMax = 0;
    float aMax = 0.0f;
    for (const SPOLY& poly : glyph.apoly)
    {
        controlMax = std::max(controlMax, int(poly.control));
        const glm::vec4 c = glm::clamp(Rgba(poly.rgba) * st.scale + st.offset, glm::vec4(0.0f), glm::vec4(255.0f));
        aMax = std::max(aMax, c.a);
        for (const auto& v : poly.axy)
        {
            const float x = v[0] / 16.0f, y = v[1] / 16.0f;
            const glm::vec2 p = ScreenFromGs(st.m[0] * x + st.m[4] * y + st.m[8], st.m[1] * x + st.m[5] * y + st.m[9]);
            if (!f) { *plo = *phi = p; f = true; }
            *plo = glm::min(*plo, p);
            *phi = glm::max(*phi, p);
        }
    }
    *pz = (float(controlMax) * 100.0f + st.depth) / 16777216.0f;
    *pa = aMax;
    return f;
}

void CHud::DrawRtgtQuad(const SELEM& elem, const HUDSTATE& st, unsigned tex)
{
    if ([] { static const bool f = std::getenv("SLY2_QUADDBG") != nullptr; return f; }()) std::printf("rtgt quad kind %d tex %u depth %.0f rect %d %d %d %d m %.2f %.2f %.1f %.1f\n", elem.kind, tex, st.depth, elem.x0, elem.y0, elem.x1, elem.y1, st.m[0], st.m[5], st.m[8], st.m[9]);
    if (elem.kind != SELEMK_Image || !tex) return;
    QUAD q;
    q.tex = tex;
    q.fReplace = true;
    const glm::vec4 c(128.0f, 128.0f, 128.0f, 128.0f);
    const float z = st.depth / 16777216.0f;
    auto pt = [&](float x, float y) {
        x /= 16.0f; y /= 16.0f;
        return ScreenFromGs(st.m[0] * x + st.m[4] * y + st.m[8], st.m[1] * x + st.m[5] * y + st.m[9]);
    };
    // STQ (0, 0) at the top left: the target's first row is its top; a GL target's top row is t = 1
    const glm::vec2 p00 = pt(elem.x0, elem.y0), p10 = pt(elem.x1, elem.y0), p01 = pt(elem.x0, elem.y1), p11 = pt(elem.x1, elem.y1);
    q.av = {{p00, c, z, {0, 1}}, {p10, c, z, {1, 1}}, {p01, c, z, {0, 0}}, {p01, c, z, {0, 0}}, {p10, c, z, {1, 1}}, {p11, c, z, {1, 0}}};
    q.mode = m_mode;
    CloseBatch();
    q.ibatch = m_abatch.size();   // drawn before the batches that follow it (the original's draw order)
    m_fBreakBatch = true;
    m_aquad.push_back(q);
}

void CHud::FillScreenRect(float x0, float y0, float x1, float y1, glm::vec4 rgba, float zRect)
{
    if (m_abatch.empty() || m_abatch.back().mode != m_mode || m_fBreakBatch)
        { m_abatch.push_back({m_mode, m_atri.size(), 0, m_aline.size(), 0}); m_fBreakBatch = false; }
    const float z = zRect;   // (1: on top)
    const VTX a{{x0, y0}, rgba, z}, b{{x1, y0}, rgba, z}, c{{x0, y1}, rgba, z}, d{{x1, y1}, rgba, z};
    m_atri.insert(m_atri.end(), {a, b, c, c, b, d});
    ctri += 2;
}

void CHud::SpritePolys(const SELEM& elem, const HUDSTATE& st, std::vector<SPRITEPOLY>& apoly)
{
    apoly.clear();
    if (elem.kind != SELEMK_Sprite) return;
    for (const SPOLY& poly : elem.apoly)
    {
        SPRITEPOLY sp;
        sp.primitive = poly.primitive;
        sp.rgba = glm::floor(glm::clamp(Rgba(poly.rgba) * st.scale + st.offset, glm::vec4(0.0f), glm::vec4(255.0f)));
        sp.z = (float(poly.control) * 100.0f + st.depth) / 16777216.0f;
        for (const auto& v : poly.axy)
        {
            const float x = v[0] / 16.0f, y = v[1] / 16.0f;
            sp.apos.push_back(ScreenFromGs(st.m[0] * x + st.m[4] * y + st.m[8], st.m[1] * x + st.m[5] * y + st.m[9]));
        }
        apoly.push_back(std::move(sp));
    }
}

glm::vec2 CHud::ScreenOfLocal(const HUDSTATE& st, glm::vec2 p)
{
    return ScreenFromGs(st.m[0] * p.x + st.m[4] * p.y + st.m[8], st.m[1] * p.x + st.m[5] * p.y + st.m[9]);
}

void CHud::FillScreenLine(glm::vec2 a, glm::vec2 b, float w, glm::vec4 rgba, float z)
{
    // (in square units: a canvas pixel is 448 / 480 as wide as high, 640 x 448 shown at 4:3)
    const float kx = 480.0f / 448.0f;
    glm::vec2 d((b.x - a.x) / kx, b.y - a.y);
    const float len = glm::length(d);
    if (len <= 1e-4f) return;
    glm::vec2 n(-d.y / len * 0.5f * w, d.x / len * 0.5f * w);
    n.x *= kx;
    const glm::vec2 apos[6] = {a + n, b + n, a - n, a - n, b + n, b - n};
    FillScreenTris(apos, 6, rgba, z);
}

void CHud::FillScreenTris(const glm::vec2* apos, int cpos, glm::vec4 rgba, float z)
{
    if (m_abatch.empty() || m_abatch.back().mode != m_mode || m_fBreakBatch)
        { m_abatch.push_back({m_mode, m_atri.size(), 0, m_aline.size(), 0}); m_fBreakBatch = false; }
    for (int i = 0; i + 2 < cpos; i += 3)
    {
        m_atri.insert(m_atri.end(), {VTX{apos[i], rgba, z}, VTX{apos[i + 1], rgba, z}, VTX{apos[i + 2], rgba, z}});
        ++ctri;
    }
}

// The canvas x / y range the whole picture covers (wider than 0..640 when the canvas is pillarboxed): screen-wide
// primitives span it.
namespace
{
void PictureExtent(float& x0, float& x1, float& y0, float& y1)
{
    // (with the canvas offset too: the split screen's two-player band passes move the canvas (splitscreen3.h FHudCanvasView);
    // without it a fade in a band pass covered the band's other half, the lower half of player 1's view and the upper of
    // player 2's (the Galleon Duel's sink fades))
    const glm::vec2 s = g_display.uiScale, o = g_display.uiOffset;
    x0 = 320.0f * (1.0f + (-1.0f - o.x) / s.x); x1 = 320.0f * (1.0f + (1.0f - o.x) / s.x);
    y0 = 224.0f * (1.0f - (1.0f - o.y) / s.y); y1 = 224.0f * (1.0f - (-1.0f - o.y) / s.y);
}
}

void CHud::Pillarbox(glm::vec4 rgba, float z)
{
    float x0, x1, y0, y1;
    PictureExtent(x0, x1, y0, y1);
    if (x0 < 0.0f) FillScreenRect(x0, y0, 0.0f, y1, rgba, z);
    if (x1 > 640.0f) FillScreenRect(640.0f, y0, x1, y1, rgba, z);
}

bool CHud::FBoundsSince(const MARK& mark, glm::vec2& lo, glm::vec2& hi) const
{
    lo = glm::vec2(FLT_MAX);
    hi = glm::vec2(-FLT_MAX);
    auto add = [&](const VTX& v) { lo = glm::min(lo, v.pos); hi = glm::max(hi, v.pos); };
    for (size_t i = mark.ctri; i < m_atri.size(); ++i) add(m_atri[i]);
    for (size_t i = mark.cline; i < m_aline.size(); ++i) add(m_aline[i]);
    for (size_t i = mark.cquad; i < m_aquad.size(); ++i)
        for (const VTX& v : m_aquad[i].av) add(v);
    return lo.x <= hi.x;
}

void CHud::ShiftSince(const MARK& mark, float dx, float dy)
{
    if(dx==0.f&&dy==0.f)return;
    const glm::vec2 delta(dx,dy);
    for (size_t i = mark.ctri; i < m_atri.size(); ++i) m_atri[i].pos += delta;
    for (size_t i = mark.cline; i < m_aline.size(); ++i) m_aline[i].pos += delta;
    for (size_t i = mark.cquad; i < m_aquad.size(); ++i)
        for (VTX& v : m_aquad[i].av) v.pos += delta;
}

void CHud::Fade(glm::vec4 rgba)
{
    float x0, x1, y0, y1;
    PictureExtent(x0, x1, y0, y1);
    if (static const bool s_f = std::getenv("SLY2N_FADEPRINT") != nullptr; s_f)
        std::printf("fade %.0f %.0f %.0f %.0f\n", rgba.r, rgba.g, rgba.b, rgba.a);
    FillScreenRect(x0, y0, x1, y1, rgba);
}

void CHud::Letterbox(float u, float hBar, glm::vec4 rgba)
{
    const float h = std::clamp(u, 0.0f, 1.0f) * hBar;
    if (h <= 0) return;
    float x0, x1, y0, y1;
    PictureExtent(x0, x1, y0, y1);
    FillScreenRect(x0, y0, x1, h, rgba);
    FillScreenRect(x0, 448 - h, x1, y1, rgba);
}

void CHud::Wipe(float u, glm::vec4 rgba, float dxEdge)
{
    float xl, xr, yt, yb;
    PictureExtent(xl, xr, yt, yb);
    const float x = xl + std::clamp(u, 0.0f, 1.0f) * (xr - xl + dxEdge);
    if (x <= xl) return;
    if (m_abatch.empty() || m_abatch.back().mode != m_mode || m_fBreakBatch)
        { m_abatch.push_back({m_mode, m_atri.size(), 0, m_aline.size(), 0}); m_fBreakBatch = false; }
    const float xs = std::max(xl, x - dxEdge);
    FillScreenRect(xl, yt, xs, yb, rgba);
    glm::vec4 c0 = rgba;
    c0.a = 0;
    const VTX a{{xs, yt}, rgba, 1.0f}, b{{x, yt}, c0, 1.0f}, c{{xs, yb}, rgba, 1.0f}, d{{x, yb}, c0, 1.0f};
    m_atri.insert(m_atri.end(), {a, b, c, c, b, d});
}

void CHud::CloseBatch()
{
    if (m_abatch.empty()) return;
    m_abatch.back().ctri = m_atri.size() - m_abatch.back().itri;
    m_abatch.back().cline = m_aline.size() - m_abatch.back().iline;
}

// orig: 0x002166B0 + 0x002162D8 + 0x00216750 (one box; no wrapping / clipping box)
void CHud::DrawText(const FONTBRX& fontBase, const FONTBRX* pfontOther, const std::string& text, float x, float y,
                    float size, float sx, float sy, int halign, glm::vec4 offset, glm::vec4 scale, glm::vec4 offsetOther)
{
    DrawTextBox(fontBase, pfontOther, text, x, y, size, sx, sy, 0.0f, 0.0f, halign, 0, offset, scale, offsetOther, 0.0f);
}

// orig3 0x265000 (the text box's layout; PAL 0x265670, KR 0x265D38). A character that takes the line past the box's width
// ends the line after its last character that allows a break (region.h FTextBreakAfter; the walk back reads the text as it
// is, codes included). A line without one ends before that character on the USA disc and goes on past the box on the
// others (region.h FTextBreakInWord), which also end the walk where the width taken back reaches the line's start: a code's
// characters count there, as text. White space at a line's start does not count, any other does, so a space past the box
// takes the word before it down.
std::string StrWrapped(const FONTBRX& fontBase, const FONTBRX* pfontOther, const std::string& text, float k88, float wBox)
{
    if (wBox <= 0.0f) return text;
    struct TCH { size_t ib; uint32_t ch; float dx; bool fCode; const FONTBRX* pfont; };
    std::vector<TCH> atch;
    const FONTBRX* pfont = &fontBase;
    for (size_t i = 0, cb = 1; i < text.size(); i += cb)
    {
        cb = 1;
        if (text[i] == '&' && i + 1 < text.size())
        {
            const bool fCode = text[i + 1] != '&';
            atch.push_back({i, '&', 0.0f, true, pfont});
            ++i;
            if (fCode)
            {
                pfont = text[i] == '.' || !pfontOther ? &fontBase : pfontOther;
                atch.push_back({i, uint8_t(text[i]), 0.0f, true, pfont});
                continue;
            }
        }
        const uint32_t ch = ChDecode(text, i, &cb);
        atch.push_back({i, ch, pfont->DxFromCh(ch) * k88, false, pfont});
    }
    std::vector<size_t> aitch;   // the lines' starts
    size_t itchLine = 0;
    float w = 0.0f;
    for (size_t i = 0; i < atch.size(); ++i)
    {
        const TCH& tch = atch[i];
        if (tch.fCode) continue;
        if (tch.ch == '\n') { itchLine = i + 1; w = 0.0f; continue; }
        if (w != 0.0f || !FTextSpace(tch.ch)) w += tch.dx;
        if (w <= wBox || w - tch.dx <= 0.0f) continue;
        size_t itch = i;
        const bool fInWord = FTextBreakInWord();
        for (float wLeft = w - tch.dx; itch > itchLine && !FTextBreakAfter(atch[itch - 1].ch); --itch)
        {
            wLeft -= tch.pfont->DxFromCh(atch[itch - 1].ch) * k88;
            if (wLeft < 1e-3f && !fInWord) itch = itchLine + 1;   // (the PS2 rounds the sum down: never a rest here)
        }
        if (itch == itchLine)
        {
            if (!fInWord) continue;
            itch = i;
        }
        aitch.push_back(itch);
        itchLine = itch;
        w = 0.0f;
        i = itch - 1;   // (the new line's first character next)
    }
    // the space a line ends with becomes the line break; after any other character one is added
    std::string out = text;
    for (size_t k = aitch.size(); k-- > 0;)
    {
        const TCH& tchPrev = atch[aitch[k] - 1];
        if (tchPrev.ch == ' ' && !tchPrev.fCode) out[tchPrev.ib] = '\n';
        else out.insert(atch[aitch[k]].ib, 1, '\n');
    }
    return out;
}

void CHud::DrawTextBox(const FONTBRX& fontBase, const FONTBRX* pfontOther, const std::string& textIn, float x, float y,
                       float size, float sx, float sy, float wBox, float hBox, int halign, int valign, glm::vec4 offset,
                       glm::vec4 scale, glm::vec4 offsetOther, float depth, bool fWrap)
{
    const float k88 = size / 51.2f;     // 0x3CA00000
    // (band2p: a text box moves as one piece: its first glyph decides)
    struct GROUP2P { int& r; GROUP2P(int& n) : r(n) { r = 1; } ~GROUP2P() { r = 0; } } group2p(m_iGroup2p);
    if (pfontOther && std::getenv("SLY2N_ICONTEXT") && textIn.find('&') != std::string::npos)
        std::fprintf(stderr, "icontext frame %d t %.3f ", g_iframeHarness, g_clock.t), std::fprintf(stderr, "'%s' off %.0f %.0f %.0f other %.0f %.0f %.0f\n", textIn.c_str(), offset.r, offset.g, offset.b, offsetOther.r, offsetOther.g, offsetOther.b);
    std::string text = pfontOther ? StrPromptFallbackText(textIn) : textIn;
    if (fWrap) text = StrWrapped(fontBase, pfontOther, text, k88, wBox);
    HUDSTATE st;
    st.scale = scale;
    st.depth = depth;
    // 0x2166B0: the box scaled by the glyph scale, lowered by the size; 0x2162D8: the screen matrix
    st.m[0] = sx * k88 * UI_KX;
    st.m[5] = sy * k88 * UI_KY;
    const float x0 = x * UI_KX + 2048.0f + GS_ORIGIN;
    float ty = (y + size * sy) * UI_KY + 2048.0f + GS_ORIGIN;
    const float dyLine = size * sy * UI_KY;
    // line widths for the alignment
    std::vector<float> awLine(1, 0.0f);
    const FONTBRX* pfont = &fontBase;
    for (size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] == '&' && i + 1 < text.size() && text[i + 1] != '&')
        {
            pfont = text[i + 1] == '.' || !pfontOther ? &fontBase : pfontOther;
            ++i;
            continue;
        }
        if (text[i] == '&') ++i;
        if (text[i] == '\n') { awLine.push_back(0.0f); continue; }
        std::size_t cb = 1;
        awLine.back() += pfont->DxFromCh(ChDecode(text, i, &cb)) * k88;
        i += cb - 1;
    }
    pfont = &fontBase;
    if (valign != 0)
    {
        const float dy = hBox * sy * UI_KY - float(awLine.size()) * dyLine;
        ty += valign == 2 ? dy : dy * 0.5f;
    }
    size_t iline = 0;
    bool fLineStart = true;
    float tx = x0;
    st.offset = offset;
    for (size_t i = 0; i < text.size(); ++i)
    {
        std::size_t cbCh = 1;
        uint32_t ch = ChDecode(text, i, &cbCh);
        i += cbCh - 1;
        if (ch == '&' && i + 1 < text.size())
        {
            if (text[i + 1] == '&') ++i;
            else
            {
                const bool fBase = text[i + 1] == '.';
                st.offset = fBase ? offset : offsetOther;
                pfont = fBase || !pfontOther ? &fontBase : pfontOther;
                ++i;
                continue;
            }
            ch = uint8_t(text[i]);
        }
        if (ch == '\n') { ++iline; fLineStart = true; ty += dyLine; continue; }
        if (fLineStart)
        {
            tx = x0;
            if (halign != 0)
            {
                const float w = awLine[std::min(iline, awLine.size() - 1)] * sx * UI_KX;
                const float d = wBox * sx * UI_KX - w;
                tx = x0 + (halign == 2 ? d : d * 0.5f);
            }
            fLineStart = false;
        }
        if (const SELEM* pglyph = pfont->PglyphFromCh(ch))
        {
            st.m[8] = tx;
            st.m[9] = ty;
            // the button icons: the bound button for the device in use (promptglyph.h; widths unchanged)
            const PROMPTGLYPH pg = pfont == pfontOther && (ch < 0x80 || !FWideText()) ? PromptGlyphFor(char(ch)) : PROMPTGLYPH{};
            glm::vec2 lo, hi;
            float z = 0.0f, a = 0.0f;
            if (pg.kind == PROMPTGLYPH::Icon && FGlyphBox(*pglyph, st, &lo, &hi, &z, &a))
            {
                // a square of the glyph's height, centred on the game's icon
                float h = hi.y - lo.y;
                const float xc = 0.5f * (lo.x + hi.x), yc = 0.5f * (lo.y + hi.y);
                // (the Start / Select glyphs are flat pills: their icons as tall as the face buttons' (Triangle's), so a
                // keycap or a pad's small button stays readable; N39)
                if (ch == '!' || ch == '_')
                    if (const SELEM* pglyphT = pfont->PglyphFromCh(uint8_t('T')))
                    {
                        glm::vec2 loT, hiT;
                        float zT, aT;
                        if (FGlyphBox(*pglyphT, st, &loT, &hiT, &zT, &aT)) h = std::max(h, hiT.y - loT.y);
                    }
                // (the canvas's pixels are 480 / 448 as wide as high: 640 x 448 shown at 4:3)
                const float hx = 0.5f * h * (480.0f / 448.0f);
                DrawTexQuad(pg.tex, xc - hx, yc - 0.5f * h, xc + hx, yc + 0.5f * h, pg.u0, pg.v0, pg.u1, pg.v1,
                            glm::vec4(128.0f, 128.0f, 128.0f, a), z, true);
            }
            else if (pg.kind == PROMPTGLYPH::Glyph && pfont->PglyphFromCh(uint8_t(pg.ch)))
                DrawSprite(*pfont->PglyphFromCh(uint8_t(pg.ch)), st);
            else DrawSprite(*pglyph, st);
        }
        else if (uint32_t ajamo[3]; CHangulJamo(ch, ajamo) && pfont->PglyphFromCh(0x1100))
        {
            // orig KR 0x2663B0 / 0x11C058: a Hangul syllable from the font's jamo, in a cell as wide as U+1100's
            // advance and a line high whose bottom is the pen: the leading consonant and the vowel over the whole
            // cell (KR table 0x343250), the final consonant as its glyph is beside a side vowel, under a horizontal
            // vowel 0.7 high, its centre moved by (-0.25, +0.19) of the cell (KR table 0x343230). Each jamo is its
            // glyph drawn at its box's left and bottom, scaled by the box against the cell (KR 0x26678C).
            const float wCell = pfont->DxFromCh(0x1100) * k88 * sx * UI_KX, hCell = dyLine;
            const bool fUnder = FHangulHorizontalVowel(ajamo[1]);
            for (int j = 0; j < 3; ++j)
            {
                const SELEM* pjamo = ajamo[j] ? pfont->PglyphFromCh(ajamo[j]) : nullptr;
                if (!pjamo) continue;
                const bool fSmall = j == 2 && fUnder;
                const float rsy = fSmall ? 0.7f : 1.0f;
                const float cx = tx + wCell * (0.5f + (fSmall ? -0.25f : 0.0f));
                const float cy = ty - hCell * (0.5f - (fSmall ? 0.19f : 0.0f));
                HUDSTATE stj = st;
                stj.m[4] *= rsy;
                stj.m[5] *= rsy;
                stj.m[8] = cx - 0.5f * wCell;
                stj.m[9] = cy + 0.5f * hCell * rsy;
                DrawSprite(*pjamo, stj);
            }
        }
        tx += pfont->DxFromCh(ch) * k88 * sx * UI_KX;
    }
}

void CHud::Flush(int width, int height)
{
    CloseBatch();
    if (!s_vao)
    {
        s_vbo = GlNewBuffer(GL_ARRAY_BUFFER, 0, nullptr, GL_STREAM_DRAW);
        if (const cane::draw::Packets* pkv = PpacketsVao())
        {
            using namespace cane::draw;
            const VertexAttrib aattr[] = {{0, 2, kAttribFloat, 0, 0, s_vbo, uint32_t(offsetof(VTX, pos)), sizeof(VTX), 0},
                                          {1, 4, kAttribFloat, 0, 0, s_vbo, uint32_t(offsetof(VTX, rgba)), sizeof(VTX), 0},
                                          {2, 1, kAttribFloat, 0, 0, s_vbo, uint32_t(offsetof(VTX, z)), sizeof(VTX), 0},
                                          {3, 2, kAttribFloat, 0, 0, s_vbo, uint32_t(offsetof(VTX, uv)), sizeof(VTX), 0}};
            s_vao = pkv->createVertexArray(aattr, 4, 0);
        }
        else
        {
        glGenVertexArrays(1, &s_vao);
        glBindVertexArray(s_vao);
        glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(VTX), reinterpret_cast<void*>(offsetof(VTX, pos)));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(VTX), reinterpret_cast<void*>(offsetof(VTX, rgba)));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(VTX), reinterpret_cast<void*>(offsetof(VTX, z)));
        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, sizeof(VTX), reinterpret_cast<void*>(offsetof(VTX, uv)));
        glBindVertexArray(0);
        }
    }
    if (FlushPackets(width, height)) return;
    glBindFramebuffer(GL_FRAMEBUFFER, g_gl.FboScene());
    glViewport(0, 0, width, height);
    glClearDepth(0.0);
    if (static const bool s_fKeepZ = std::getenv("SLY2N_HUDKEEPZ") != nullptr; !s_fKeepZ) glClear(GL_DEPTH_BUFFER_BIT);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glEnable(GL_DEPTH_TEST);
    // (Sly 3: the 2D depth test keeps the first of equal depths: a sprite's earlier polygons stay over its later ones,
    // e.g. the prompt 1058's arrows (the yellow fan over the orange border strips), as the reference / PCSX2 show; Sly 2:
    // GEQUAL. SLY3_HUDGEQUAL=1: Sly 2's)
    static const bool s_fGequal = std::getenv("SLY3_HUDGEQUAL") != nullptr;
    glDepthFunc(s_fGequal ? GL_GEQUAL : GL_GREATER);
    glDepthMask(GL_TRUE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (g_fHudAlphaLayer) glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GLboolean(g_fHudAlphaLayer));
    glHudShader.Use();
    glUniform4f(glHudShader.Loc("uCanvas"), g_display.uiScale.x, g_display.uiScale.y, g_display.uiOffset.x, g_display.uiOffset.y);
    glBindVertexArray(s_vao);
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    // one buffer: the triangles, the lines, the quads
#if SLY2_FASTPATHS
    // (the Switch: each part written into the buffer where it goes, not gathered into one array first and copied again)
    std::vector<size_t> aivtxQuad;
    size_t cvtx = m_atri.size() + m_aline.size();
    for (const QUAD& q : m_aquad) { aivtxQuad.push_back(cvtx); cvtx += q.av.size(); }
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(cvtx * sizeof(VTX)), nullptr, GL_STREAM_DRAW);
    size_t ivtx = 0;
    auto put = [&](const VTX* pv, size_t c) {
        if (c) glBufferSubData(GL_ARRAY_BUFFER, GLintptr(ivtx * sizeof(VTX)), GLsizeiptr(c * sizeof(VTX)), pv);
        ivtx += c;
    };
    put(m_atri.data(), m_atri.size());
    put(m_aline.data(), m_aline.size());
    for (const QUAD& q : m_aquad) put(q.av.data(), q.av.size());
#else
    std::vector<VTX> av = m_atri;
    av.insert(av.end(), m_aline.begin(), m_aline.end());
    std::vector<size_t> aivtxQuad;
    for (const QUAD& q : m_aquad) { aivtxQuad.push_back(av.size()); av.insert(av.end(), q.av.begin(), q.av.end()); }
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(av.size() * sizeof(VTX)), av.data(), GL_STREAM_DRAW);
#endif
    glLineWidth(std::max(1.0f, float(height) / 448.0f));
    glClearStencil(0);
    glStencilMask(0xFF);
    glClear(GL_STENCIL_BUFFER_BIT);
    const GLint locTextured = glHudShader.Loc("fTextured"), locTex = glHudShader.Loc("tex"), locNz = glHudShader.Loc("fAlphaNonZero");
    static const bool s_fNoTest = std::getenv("SLY2_RTGTNOTEST") != nullptr;
    auto setMode = [&](int mode) {
        // the 2D modes of 0x217298 (MSCAL pairs into P_K21's GS-state blocks), as the HUD uses them around a
        // masked piece: 1 writes the mask, 3 draws inside it, 2 clears it, 4 (and 0) draw normally.
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GLboolean(g_fHudAlphaLayer));
        glDisable(GL_STENCIL_TEST);
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
        if (mode == 1 || mode == 2)
        {
            glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            glDisable(GL_DEPTH_TEST);
            glEnable(GL_STENCIL_TEST);
            glStencilFunc(GL_ALWAYS, mode == 1 ? 1 : 0, 0xFF);
            glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
        }
        else if (mode == 3)
        {
            glEnable(GL_STENCIL_TEST);
            glStencilFunc(GL_EQUAL, 1, 0xFF);
            glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
        }
    };
    size_t iquad = 0;
    auto drawQuadsBefore = [&](size_t ibatch) {
        for (; iquad < m_aquad.size() && m_aquad[iquad].ibatch <= ibatch; ++iquad)
        {
            const QUAD& q = m_aquad[iquad];
            setMode(q.mode);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, q.tex);
            glBindSampler(0, 0);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            // TEX1 0x60: linear, no mips (the prompt atlases, the HQ logo and texture mods keep their mipmaps)
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, q.fMip || FTextureIsMod(q.tex) ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glUniform1i(locTextured, 1);
            glUniform1i(locTex, 0);
            glUniform1i(locNz, (q.fReplace || q.fAlphaTest) && !s_fNoTest ? 1 : 0);
            if (q.fReplace) glDisable(GL_BLEND);
            glDrawArrays(GL_TRIANGLES, GLint(aivtxQuad[iquad]), GLsizei(q.av.size()));
            if (q.fReplace) glEnable(GL_BLEND);
            glUniform1i(locNz, 0);
            glUniform1i(locTextured, 0);
        }
    };
    for (size_t ib = 0; ib < m_abatch.size(); ++ib)
    {
        const BATCH& b = m_abatch[ib];
        drawQuadsBefore(ib);
        setMode(b.mode);
        if (b.ctri) glDrawArrays(GL_TRIANGLES, GLint(b.itri), GLsizei(b.ctri));
        if (b.cline) glDrawArrays(GL_LINES, GLint(m_atri.size() + b.iline), GLsizei(b.cline));
    }
    drawQuadsBefore(m_abatch.size());
    glDisable(GL_STENCIL_TEST);
    glUniform1i(glHudShader.Loc("fAlphaNonZero"), 0);
    glUniform1i(glHudShader.Loc("fTextured"), 0);
    glBindVertexArray(0);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_BLEND);
}

// (draw packets, platform/draw_packet.h: the Vulkan renderer; the GL-style state afterwards as Flush's GL calls below
// leave it. Each mode / quad kind one State: the stencil of modes 0 / 4 left as the GL calls leave it (kKeepStencil),
// the uniforms fTextured / fAlphaNonZero / tex as each State's constants, uCanvas as setConstant.)
bool CHud::FlushPackets(int width, int height)
{
    using namespace cane::draw;
    const Packets* pk = cane::gl::ActiveBackend() ? cane::gl::ActiveBackend()->packets : nullptr;
    if (!pk || !pk->drawArraysMode || !pk->textureParams || !pk->beginPass || !pk->clear || !pk->applyState || !pk->bindTexture ||
        !pk->setConstant)
        return false;
    static const bool s_fKeepZ = std::getenv("SLY2N_HUDKEEPZ") != nullptr;
    if (s_fKeepZ) return false;
    static const bool s_fNoTest = std::getenv("SLY2_RTGTNOTEST") != nullptr;
    // states: [alpha layer][mode 0..3][kind: 0 batch, 1 quad, 2 quad alpha-tested, 3 quad replaced, 4 replaced alpha-tested],
    // [2] the base state the GL calls set first, the end state
    static uint32_t s_aid[2][4][5], s_aidBase[2], s_aidEnd[2];
    static GLuint s_prog = 0;
    static GLint s_locCanvas = -1;
    const GLuint prog = glHudShader.ID;
    if (s_prog != prog)
    {
        const GLint locTextured = glHudShader.Loc("fTextured"), locTex = glHudShader.Loc("tex"), locNz = glHudShader.Loc("fAlphaNonZero");
        s_locCanvas = glHudShader.Loc("uCanvas");
        auto make = [&](bool fAlpha, int mode, int kind) {
            State st;
            st.program = prog;
            const bool fReplace = kind >= 3;
            st.blend = fReplace ? 0 : 1;
            st.srcColor = st.srcAlpha = kFactorSrcAlpha;
            st.dstColor = st.dstAlpha = kFactorOneMinusSrcAlpha;
            if (fAlpha) st.srcAlpha = kFactorOne;
            st.cull = 0;
            st.depthWrite = 1;
            st.depthCompare = std::getenv("SLY3_HUDGEQUAL") ? kGreaterEqual : kGreater;   // (as the GL calls: Sly 3 keeps the first of equal depths)
            const bool fMask = mode == 1 || mode == 2;
            st.colorMask = fMask ? 0 : uint8_t(fAlpha ? 0xF : 0x7);
            st.depthTest = fMask ? 0 : 1;
            st.stencilTest = mode != 0;
            if (fMask)
                st.stencilCompare = kAlways, st.stencilRef = mode == 1 ? 1 : 0, st.stencilPass = kStencilReplace;
            else if (mode == 3)
                st.stencilCompare = kEqual, st.stencilRef = 1;
            else st.keep = kKeepStencil;
            const bool fTextured = kind >= 1 && kind <= 4;
            const bool fNz = (kind == 2 || kind == 4);
            if (locTextured >= 0) st.aconst[st.cconst++] = {locTextured, fTextured ? 1u : 0u};
            if (locNz >= 0) st.aconst[st.cconst++] = {locNz, fNz ? 1u : 0u};
            if (locTex >= 0) st.aconst[st.cconst++] = {locTex, 0};
            return st;
        };
        for (int a = 0; a < 2; ++a)
        {
            for (int m = 0; m < 4; ++m)
                for (int k = 0; k < 5; ++k) s_aid[a][m][k] = pk->createState(make(a != 0, m, k));
            s_aidBase[a] = pk->createState(make(a != 0, 0, 0));
            State st = make(a != 0, 0, 0);
            // (the end: blend off, all colours written, the stencil test off; the HUD's uniforms 0)
            st.blend = 0;
            st.colorMask = 0xF;
            st.cconst = 0;
            if (locTextured >= 0) st.aconst[st.cconst++] = {locTextured, 0};
            if (locNz >= 0) st.aconst[st.cconst++] = {locNz, 0};
            s_aidEnd[a] = pk->createState(st);
        }
        s_prog = prog;
    }
    const int a = g_fHudAlphaLayer ? 1 : 0;
    bool fOk = s_aidBase[a] && s_aidEnd[a];
    for (int m = 0; m < 4 && fOk; ++m)
        for (int k = 0; k < 5 && fOk; ++k) fOk = s_aid[a][m][k] != 0;
    if (!fOk) return false;
    Pass ps;
    ps.framebuffer = g_gl.FboScene();
    ps.viewport[2] = width, ps.viewport[3] = height;
    pk->beginPass(ps);
    {
        Clear c;   // (glClearDepth(0) + glClear(GL_DEPTH_BUFFER_BIT) under the masks and scissor as they are)
        c.clear = kClearDepth;
        c.depth = 0.0f;
        c.stencilMaskKept = 1;
        pk->clear(c);
    }
    pk->applyState(s_aidBase[a]);
    const float canvas[4] = {g_display.uiScale.x, g_display.uiScale.y, g_display.uiOffset.x, g_display.uiOffset.y};
    if (s_locCanvas >= 0) pk->setConstant(prog, s_locCanvas, canvas, sizeof canvas);
    // one buffer: the triangles, the lines, the quads (written in place when the backend can)
    const cane::draw::Packets* const pkb = PpacketsBuf();   // (native buffers: by name, no binding)
    if (!pkb) glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    std::vector<size_t> aivtxQuad;
    aivtxQuad.reserve(m_aquad.size());
    size_t cvtx = m_atri.size() + m_aline.size();
    for (const QUAD& q : m_aquad) { aivtxQuad.push_back(cvtx); cvtx += q.av.size(); }
    VTX* pvtx = pk->mapStream && cvtx ? static_cast<VTX*>(pk->mapStream(s_vbo, cvtx * sizeof(VTX))) : nullptr;
    if (pvtx)
    {
        auto put = [&](const VTX* pv, size_t c) {
            if (c) std::memcpy(static_cast<void*>(pvtx), pv, c * sizeof(VTX));
            pvtx += c;
        };
        put(m_atri.data(), m_atri.size());
        put(m_aline.data(), m_aline.size());
        for (const QUAD& q : m_aquad) put(q.av.data(), q.av.size());
    }
    else
    {
        if (pkb) pkb->bufferData(s_vbo, cvtx * sizeof(VTX), nullptr, cane::draw::kBufferStream);
        else glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(cvtx * sizeof(VTX)), nullptr, GL_STREAM_DRAW);
        size_t ivtx = 0;
        auto put = [&](const VTX* pv, size_t c) {
            if (c && pkb) pkb->bufferSubData(s_vbo, ivtx * sizeof(VTX), c * sizeof(VTX), pv);
            else if (c) glBufferSubData(GL_ARRAY_BUFFER, GLintptr(ivtx * sizeof(VTX)), GLsizeiptr(c * sizeof(VTX)), pv);
            ivtx += c;
        };
        put(m_atri.data(), m_atri.size());
        put(m_aline.data(), m_aline.size());
        for (const QUAD& q : m_aquad) put(q.av.data(), q.av.size());
    }
    const float lineWidth = std::max(1.0f, float(height) / 448.0f);
    {
        Clear c;   // (glClearStencil(0), glStencilMask(0xFF), glClear(GL_STENCIL_BUFFER_BIT))
        c.clear = kClearStencil;
        c.stencil = 0;
        c.stencilWriteMask = c.stencilWriteMaskAfter = 0xFF;
        pk->clear(c);
    }
    auto modeOf = [](int mode) { return mode == 1 || mode == 2 || mode == 3 ? mode : 0; };
    size_t iquad = 0;
    auto drawQuadsBefore = [&](size_t ibatch) {
        for (; iquad < m_aquad.size() && m_aquad[iquad].ibatch <= ibatch; ++iquad)
        {
            const QUAD& q = m_aquad[iquad];
            pk->bindTexture(0, q.tex, 0, 0);
            // TEX1 0x60: linear, no mips (the prompt atlases, the HQ logo and texture mods keep their mipmaps)
            pk->textureParams(q.tex, kWrapClampToEdge, kWrapClampToEdge, q.fMip || FTextureIsMod(q.tex) ? kFilterLinearMipLinear : kFilterLinear,
                              kFilterLinear);
            const bool fNz = (q.fReplace || q.fAlphaTest) && !s_fNoTest;
            const int kind = (q.fReplace ? 3 : 1) + (fNz ? 1 : 0);
            pk->drawArraysMode(s_aid[a][modeOf(q.mode)][kind], s_vao, kTriangles, uint32_t(aivtxQuad[iquad]), uint32_t(q.av.size()), lineWidth,
                               nullptr, 0);
        }
    };
    for (size_t ib = 0; ib < m_abatch.size(); ++ib)
    {
        const BATCH& b = m_abatch[ib];
        drawQuadsBefore(ib);
        const uint32_t id = s_aid[a][modeOf(b.mode)][0];
        // (applied even without a draw: the GL calls set the mode's state either way)
        if (!b.ctri && !b.cline) pk->applyState(id);
        if (b.ctri) pk->drawArraysMode(id, s_vao, kTriangles, uint32_t(b.itri), uint32_t(b.ctri), lineWidth, nullptr, 0);
        if (b.cline) pk->drawArraysMode(id, s_vao, kLines, uint32_t(m_atri.size() + b.iline), uint32_t(b.cline), lineWidth, nullptr, 0);
    }
    drawQuadsBefore(m_abatch.size());
    // (no primitives: the end state, the line width and vertex array 0 as the GL calls leave them)
    pk->drawArraysMode(s_aidEnd[a], 0, kTriangles, 0, 0, lineWidth, nullptr, 0);
    return true;
}

namespace
{
struct RAMVIEW
{
    std::vector<uint8_t> ram;
    uint32_t U32(uint32_t va) const { uint32_t v = 0; std::memcpy(&v, ram.data() + (va & 0x1FFFFFF), 4); return v; }
    float F32(uint32_t va) const { float v = 0; std::memcpy(&v, ram.data() + (va & 0x1FFFFFF), 4); return v; }
    bool Valid(uint32_t va) const { va &= 0x1FFFFFF; return va >= 0x100000 && va + 0x40 < ram.size(); }
};

// The loaded element that the RAM element at e (+0 index, +4 kind, +8 its screen object (oid at +0x18)) was
// loaded into: its array starts at e - index * 0x40, which is either the object's own (+0x54) or a set element's
// (+0x14) of the same object.
std::map<uint32_t, uint32_t> s_mpsetbase;   // RAM element array -> the RAM set element holding it
const SELEM* PelemAt(const RAMVIEW& r, uint32_t e, const std::vector<std::shared_ptr<SCREENOBJ>>& aso)
{
    const uint32_t idx = r.U32(e), kind = r.U32(e + 4);
    const uint32_t pso = r.U32(e + 8);
    if (!r.Valid(pso)) return nullptr;
    const int32_t oid = int32_t(r.U32(pso + 0x18));
    const uint32_t base = e - idx * 0x40;
    for (const auto& p : aso)
    {
        if (p->oid != oid) continue;
        const std::vector<SELEM>* paelem = &p->aelem;
        if (base != r.U32(pso + 0x54))
        {
            auto it = s_mpsetbase.find(base);
            if (it == s_mpsetbase.end()) continue;
            const uint32_t iset = r.U32(it->second);
            if (iset >= p->aelem.size() || p->aelem[iset].kind != SELEMK_Set) continue;
            paelem = &p->aelem[iset].asub;
        }
        if (idx < paelem->size() && (*paelem)[idx].kind == kind) return &(*paelem)[idx];
    }
    return nullptr;
}
const SELEM* PelemFromRam(const RAMVIEW& r, uint32_t e, const std::vector<std::shared_ptr<SCREENOBJ>>& aso) { return PelemAt(r, e, aso); }

const SELEM* PquadFromRam(const RAMVIEW& r, uint32_t e, const std::vector<std::shared_ptr<SCREENOBJ>>& aso) { return PelemAt(r, e, aso); }

void ReadState(const RAMVIEW& r, uint32_t pst, HUDSTATE& st)
{
    // the 3 qw at VU 4: +8 depth, +0xC revealed count, +0x10 offset, +0x20 scale
    st.depth = r.F32(pst + 8);
    st.cvtxReveal = int(r.U32(pst + 0xC));
    for (int i = 0; i < 4; ++i)
    {
        st.offset[i] = r.F32(pst + 0x10 + 4 * i);
        st.scale[i] = r.F32(pst + 0x20 + 4 * i);
    }
}
}  // namespace

int CDrawHudFromRam(const std::string& ramPath, const std::vector<std::shared_ptr<SCREENOBJ>>& aso, std::string& log)
{
    RAMVIEW r;
    {
        std::ifstream in(ramPath, std::ios::binary);
        r.ram.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    if (r.ram.size() < 0x2000000) { log = "no RAM"; return 0; }
    g_hud.SetMode(0);
    // chain -> RAM element (kind 1, +0x1C its chain), from every 0x40-aligned record that looks like one
    std::map<uint32_t, uint32_t> mpchain, mpquad;
    s_mpsetbase.clear();
    for (uint32_t e = 0x100000; e + 0x40 < 0x2000000; e += 0x10)
    {
        const uint32_t kind = r.U32(e + 4);
        if (kind == 8 && r.Valid(r.U32(e + 8)) && r.Valid(r.U32(e + 0x14))) s_mpsetbase.emplace(r.U32(e + 0x14), e);
        if ((kind == 6 || kind == 7) && r.Valid(r.U32(e + 8)))
        {
            const uint32_t chainQ = r.U32(e + (kind == 6 ? 0x1C : 0x18));
            if (r.Valid(chainQ) && !(chainQ & 0xF)) mpquad.emplace(chainQ, e);
            continue;
        }
        if (kind != 1) continue;
        const uint32_t chain = r.U32(e + 0x1C);
        if (!r.Valid(chain) || (chain & 0xF)) continue;
        if (!r.Valid(r.U32(e + 8))) continue;
        mpchain.emplace(chain, e);
    }
    // the kind-21 RPLs, in the order DrawRpl sends them (near to far: z descending)
    struct REC { float z; uint32_t a, b; };
    std::vector<REC> arec;
    for (uint32_t p = 0x3B3980; p < 0x3B3980 + 8192 * 16; p += 16)
        if (r.U32(p) == 21 && r.Valid(r.U32(p + 8))) arec.push_back({r.F32(p + 4), r.U32(p + 8), r.U32(p + 12)});
    std::stable_sort(arec.begin(), arec.end(), [](const REC& x, const REC& y) { return x.z < y.z; });
    int cdrawn = 0, cmiss = 0;
    char sz[256];
    std::string quads;
    for (const REC& rec : arec)
    {
        // walk the packet's DMA list: cnt tags with UNPACKs to VU 0 (matrix, 4 qw), 2 (matrix row 2), 4 (state,
        // 3 qw); call tags to element chains; ret ends it (0x217058 / 0x2174C8)
        HUDSTATE st;
        uint32_t pc = rec.a;
        uint32_t chain = rec.b;
        for (int guard = 0; guard < 4096 && r.Valid(pc); ++guard)
        {
            const uint32_t tag = r.U32(pc);
            const uint32_t id = (tag >> 28) & 7, qwc = tag & 0xFFFF;
            if (id == 1 && r.U32(pc + 16) == 0x13000000u && (r.U32(pc + 20) >> 24) == 0x14)
            {
                // 0x217298's mode packet: FLUSHA, MSCAL a, MSCAL b, FLUSHA
                const uint32_t a = (r.U32(pc + 20) & 0xFFFF) << 3, b = (r.U32(pc + 24) & 0xFFFF) << 3;
                const int mode = a == 0x00 && b == 0xC0 ? 1 : a == 0x30 && b == 0xC0 ? 2 : a == 0x100 && b == 0x60 ? 3 : a == 0x100 && b == 0x90 ? 4 : 0;
                g_hud.SetMode(mode);
                break;
            }
            if (id == 1)  // cnt: VIF codes in the 8 bytes after the tag then data
            {
                uint32_t q = pc + 8;
                const uint32_t end = pc + 16 + qwc * 16;
                while (q < end)
                {
                    const uint32_t vif = r.U32(q);
                    q += 4;
                    if ((vif >> 24) == 0x6C)   // UNPACK V4-32
                    {
                        const uint32_t num = (vif >> 16) & 0xFF, addr = vif & 0x3FF;
                        for (uint32_t k = 0; k < num * 4; ++k)
                        {
                            const uint32_t qw = addr + k / 4;
                            const float v = r.F32(q + 4 * k);
                            if (qw < 4) st.m[qw * 4 + k % 4] = v;
                            else if (qw < 7)
                            {
                                const uint32_t o = (qw - 4) * 16 + (k % 4) * 4;
                                if (o == 8) st.depth = v;
                                else if (o == 0xC) st.cvtxReveal = int(r.U32(q + 4 * k));
                                else if (o >= 0x10 && o < 0x20) st.offset[(o - 0x10) / 4] = v;
                                else if (o >= 0x20) st.scale[(o - 0x20) / 4] = v;
                            }
                        }
                        q += num * 16;
                    }
                }
                pc = end;
                continue;
            }
            if (id == 5 || id == 3)  // call / ref: an element chain
            {
                const uint32_t addr = r.U32(pc + 4);
                auto it = mpchain.find(addr);
                const SELEM* pelem = it != mpchain.end() ? PelemFromRam(r, it->second, aso) : nullptr;
                if (pelem && [] { static const bool f = std::getenv("SLY2_HUDRAMDBG") != nullptr; return f; }())
                    std::printf("ram sprite elem %u z %.0f rpl %.0f m %.2f %.2f pos %.1f %.1f off %.0f %.0f %.0f %.0f scale %.2f %.2f %.2f %.2f\n", pelem->idx, st.depth, rec.z, st.m[0], st.m[5],
                                (st.m[8] - 786432.0f - 1792.0f) / 0.8f, (st.m[9] - 786432.0f - 1936.0f) / UI_KY, st.offset.r, st.offset.g, st.offset.b, st.offset.a,
                                st.scale.r, st.scale.g, st.scale.b, st.scale.a);
                if (pelem) { g_hud.DrawSprite(*pelem, st); ++cdrawn; }
                else if (auto iq = mpquad.find(addr); iq != mpquad.end())
                {
                    const uint32_t e = iq->second;
                    std::snprintf(sz, sizeof(sz), " quad(kind %u id 0x%X)", r.U32(e + 4), r.U32(e + 0x10));
                    quads += sz;
                    if (const SELEM* pq = PquadFromRam(r, e, aso)) { g_hud.DrawQuad(*pq, st); ++cdrawn; }
                }
                else
                {
                    ++cmiss;
                    std::snprintf(sz, sizeof(sz), " miss(call 0x%X%s)", addr, it != mpchain.end() ? " elem" : "");
                    quads += sz;
                }
                pc += 16;
                continue;
            }
            break;   // ret / end
        }
        static const char* const s_szHudSkip = std::getenv("SLY2_HUDSKIP");
        if (chain && s_szHudSkip && std::strtoul(s_szHudSkip, nullptr, 16) == chain) chain = 0;
        if (chain)
        {
            auto it = mpchain.find(chain);
            const SELEM* pelem = it != mpchain.end() ? PelemFromRam(r, it->second, aso) : nullptr;
            if (pelem && [] { static const bool f = std::getenv("SLY2_HUDRAMDBG") != nullptr; return f; }())
                std::printf("ram chain elem %u z %.0f rpl %.0f m %.2f %.2f pos %.1f %.1f off %.0f %.0f %.0f %.0f scale %.2f %.2f %.2f %.2f\n", pelem->idx, st.depth, rec.z, st.m[0], st.m[5],
                            (st.m[8] - 786432.0f - 1792.0f) / 0.8f, (st.m[9] - 786432.0f - 1936.0f) / UI_KY, st.offset.r, st.offset.g, st.offset.b, st.offset.a,
                            st.scale.r, st.scale.g, st.scale.b, st.scale.a);
            if (pelem) { g_hud.DrawSprite(*pelem, st); ++cdrawn; }
            else if (auto iq = mpquad.find(chain); iq != mpquad.end() && PquadFromRam(r, iq->second, aso))
            {
                g_hud.DrawQuad(*PquadFromRam(r, iq->second, aso), st);
                ++cdrawn;
            }
            else
            {
                ++cmiss;
                std::snprintf(sz, sizeof(sz), " miss(B 0x%X%s)", chain, it != mpchain.end() ? " elem" : "");
                quads += sz;
            }
        }
    }
    std::snprintf(sz, sizeof(sz), "%zu kind-21 RPLs, %d sprites drawn, %d unmatched", arec.size(), cdrawn, cmiss);
    log = sz + quads;
    return cdrawn;
}
