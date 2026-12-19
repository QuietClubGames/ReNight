// Direct3D 11 backend for the overlay UI (ui.h): rounded rectangles drawn as signed-distance shapes in the
// pixel shader (crisp at any size, soft shadows for free) and text from a glyph atlas rasterised with GDI at
// the exact pixel size of the current window, so it is always sharp.
//
// Adapted from ReLayer (port/pc/ui_d3d11.c), Copyright (c) 2026 The ReLayer project, MIT License
// (see LICENSE-ReLayer.txt in this folder). Converted to C++; the menu art is looked for next to the exe.
#include "fe_internal.h"
#include "ui.h"
#include <wincodec.h>
#include "../menu_art.h"
#include <algorithm>
#include <random>
#include <vector>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

struct UVtx {
    float x, y;          // pixels
    float u, v;
    uint32_t col;        // RGBA8
    float lx, ly;        // position relative to the rectangle centre, pixels
    float hx, hy;        // half size
    float radius, border, feather, mode;   // mode 0 = shape, 1 = text, 2 = art, 3 = save picture, 4 = toned art
    uint32_t bcol;
};

template <class T> static void rel(T*& p) { if (p) { p->Release(); p = nullptr; } }

// ---------------------------------------------------------------- fonts
struct Glyph { float u0, v0, u1, v1, w, h, xoff, adv; };
struct Font { Glyph g[128 + 32]; float line_h, ascent; int extra_cp[32]; int nextra; };

static const int k_extra[] = {0x00D7, 0x203A, 0x2039, 0x2022, 0x25CF, 0x2014, 0x00B7, 0x2026, 0x2190, 0x2192,
                              0x2191, 0x2193, 0x2713,
                              0x2715, 0x25CB, 0x25A1, 0x25B3, 0x2212,    // PlayStation's face buttons, Switch's minus
                              // the menu's section symbols (UI_FONT_ICON): play, slots, picture, note, cross, star,
                              // arrows both ways, power
                              0x25B6, 0x25E7, 0x25A3, 0x266A, 0x271A, 0x2605, 0x21C4, 0x23FB};
static Font g_fonts[UI_FONT_COUNT];
static float g_font_scale;               // pixels per virtual unit the atlas was built for
static ID3D11Texture2D* atlas_tex;
static ID3D11ShaderResourceView* atlas_srv;

struct FontSpec { const char *face, *fallback; int weight; float size; int italic = 0; };
static const FontSpec k_font_spec[UI_FONT_COUNT] = {
    {"Segoe UI Semibold", "Segoe UI", FW_SEMIBOLD, 25},          // UI_FONT_BODY
    {"Segoe UI", "Segoe UI", FW_NORMAL, 23},                     // UI_FONT_VALUE
    {"Segoe UI Semibold", "Segoe UI", FW_SEMIBOLD, 19},          // UI_FONT_SMALL
    {"Bahnschrift SemiBold", "Segoe UI Semibold", FW_SEMIBOLD, 25},   // UI_FONT_HEAD
    {"Bahnschrift Bold", "Segoe UI Black", FW_BOLD, 50},         // UI_FONT_TITLE
    {"Bahnschrift Bold", "Segoe UI Black", FW_BOLD, 38, 1},      // UI_FONT_CAT
    {"Bahnschrift Bold", "Segoe UI Black", FW_BOLD, 96, 1},      // UI_FONT_HUGE
    {"Segoe UI Symbol", "Segoe UI", FW_NORMAL, 28},              // UI_FONT_ICON
};

static Glyph* glyph_for(Font* f, int cp) {
    if (cp >= 32 && cp < 127) return &f->g[cp];
    for (int i = 0; i < f->nextra; i++) if (f->extra_cp[i] == cp) return &f->g[128 + i];
    return &f->g[(int)'?'];
}

static int build_atlas(float scale) {
    const int AW = 2048, AH = 2048;
    uint8_t* pix = (uint8_t*)calloc((size_t)AW * AH, 1);
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = 256; bi.bmiHeader.biHeight = -256; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ oldbmp = SelectObject(dc, bmp);
    SetTextColor(dc, RGB(255, 255, 255));
    SetBkColor(dc, RGB(0, 0, 0));
    SetBkMode(dc, OPAQUE);
    int pen_x = 1, pen_y = 1, row_h = 0;
    const int nextra = (int)(sizeof k_extra / sizeof k_extra[0]);
    for (int fi = 0; fi < UI_FONT_COUNT; fi++) {
        Font* f = &g_fonts[fi];
        memset(f, 0, sizeof *f);
        int px = (int)lroundf(k_font_spec[fi].size * scale);
        if (px < 8) px = 8;
        const DWORD it = (DWORD)k_font_spec[fi].italic;
        HFONT font = CreateFontA(-px, 0, 0, 0, k_font_spec[fi].weight, it, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, k_font_spec[fi].face);
        HGDIOBJ oldf = SelectObject(dc, font);
        char got[64] = {0};
        GetTextFaceA(dc, sizeof got, got);
        if (_stricmp(got, k_font_spec[fi].face) != 0) {         // not installed: fall back
            SelectObject(dc, oldf);
            DeleteObject(font);
            font = CreateFontA(-px, 0, 0, 0, k_font_spec[fi].weight, it, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                               CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, k_font_spec[fi].fallback);
            oldf = SelectObject(dc, font);
        }
        TEXTMETRICA tm;
        GetTextMetricsA(dc, &tm);
        // Symbols the face lacks (Segoe UI has no cross or triangle) come from Segoe UI Symbol at the same size,
        // moved so the two fonts' baselines meet.
        HFONT sym = CreateFontA(-px, 0, 0, 0, k_font_spec[fi].weight, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                                CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, "Segoe UI Symbol");
        int sym_dy = 0;
        {
            HGDIOBJ o = SelectObject(dc, sym);
            TEXTMETRICA st;
            GetTextMetricsA(dc, &st);
            sym_dy = tm.tmAscent - st.tmAscent;
            SelectObject(dc, o);
        }
        f->line_h = (float)tm.tmHeight;
        f->ascent = (float)tm.tmAscent;
        f->nextra = nextra;
        for (int i = 0; i < nextra; i++) f->extra_cp[i] = k_extra[i];
        int total = 95 + nextra;
        for (int gi = 0; gi < total; gi++) {
            int cp = gi < 95 ? 32 + gi : k_extra[gi - 95];
            Glyph* g = gi < 95 ? &f->g[cp] : &f->g[128 + (gi - 95)];
            WCHAR wc = (WCHAR)cp;
            WORD gidx = 0;
            const bool use_sym = cp > 0x2000 && GetGlyphIndicesW(dc, &wc, 1, &gidx, GGI_MARK_NONEXISTING_GLYPHS) == 1 &&
                                 gidx == 0xFFFF;
            if (use_sym) SelectObject(dc, sym);
            ABC abc;
            if (!GetCharABCWidthsW(dc, (UINT)cp, (UINT)cp, &abc)) { SIZE sz; GetTextExtentPoint32W(dc, &wc, 1, &sz); abc.abcA = 0; abc.abcB = (UINT)sz.cx; abc.abcC = 0; }
            int pad = 2, left = abc.abcA < 0 ? -abc.abcA : 0;
            // (italic letters lean out past their advance: room for that)
            int cw = left + (int)abc.abcB + (abc.abcA > 0 ? abc.abcA : 0) + 2 * pad + (it ? tm.tmHeight / 5 : 0), ch = tm.tmHeight;
            if (cw > 250) cw = 250;
            memset(bits, 0, 256 * 256 * 4);
            TextOutW(dc, pad + left, use_sym ? sym_dy : 0, &wc, 1);
            GdiFlush();
            if (use_sym) SelectObject(dc, font);
            if (pen_x + cw >= AW) { pen_x = 1; pen_y += row_h + 1; row_h = 0; }
            if (pen_y + ch >= AH) break;
            for (int y = 0; y < ch && y < 256; y++)
                for (int x = 0; x < cw; x++)
                    pix[(size_t)(pen_y + y) * AW + pen_x + x] = ((uint8_t*)bits)[(y * 256 + x) * 4 + 1];
            g->u0 = (float)pen_x / AW; g->v0 = (float)pen_y / AH;
            g->u1 = (float)(pen_x + cw) / AW; g->v1 = (float)(pen_y + ch) / AH;
            g->w = (float)cw; g->h = (float)ch;
            g->xoff = (float)(-pad - left);
            g->adv = (float)(abc.abcA + (int)abc.abcB + abc.abcC);
            pen_x += cw + 1;
            if (ch > row_h) row_h = ch;
        }
        SelectObject(dc, oldf);
        DeleteObject(font);
        DeleteObject(sym);
    }
    SelectObject(dc, oldbmp);
    DeleteObject(bmp);
    DeleteDC(dc);

    rel(atlas_srv);
    rel(atlas_tex);
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = AW; td.Height = AH; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = {pix, AW, 0};
    HRESULT hr = d3d_dev()->CreateTexture2D(&td, &sd, &atlas_tex);
    free(pix);
    if (FAILED(hr)) return 0;
    d3d_dev()->CreateShaderResourceView(atlas_tex, nullptr, &atlas_srv);
    g_font_scale = scale;
    return atlas_srv != nullptr;
}

// ---------------------------------------------------------------- draw list
static UVtx* uv_list;
static int uv_n, uv_cap;
static float g_scale, g_ox, g_oy;        // virtual -> pixels

static UVtx* push(int n) {
    if (uv_n + n > uv_cap) { uv_cap = (uv_n + n) * 2; uv_list = (UVtx*)realloc(uv_list, sizeof(UVtx) * (size_t)uv_cap); }
    UVtx* v = &uv_list[uv_n];
    uv_n += n;
    return v;
}

static uint32_t rgba_to_abgr(uint32_t c) {     // 0xRRGGBBAA -> bytes R,G,B,A in memory (R8G8B8A8)
    return ((c >> 24) & 0xFF) | (((c >> 16) & 0xFF) << 8) | (((c >> 8) & 0xFF) << 16) | ((c & 0xFF) << 24);
}

static const int k_quad[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};

void uip_rect(float x, float y, float w, float h, float radius, uint32_t top, uint32_t bottom,
              float border, uint32_t border_col, float feather) {
    if (w <= 0 || h <= 0) return;
    float s = g_scale;
    float X = g_ox + x * s, Y = g_oy + y * s, Wp = w * s, Hp = h * s;
    float R = radius * s, B = border * s, F = feather * s;
    if (R > Wp / 2) R = Wp / 2;
    if (R > Hp / 2) R = Hp / 2;
    float grow = F + 1.5f;
    float cx = X + Wp / 2, cy = Y + Hp / 2;
    float xs[2] = {X - grow, X + Wp + grow}, ys[2] = {Y - grow, Y + Hp + grow};
    uint32_t ct = rgba_to_abgr(top), cb = rgba_to_abgr(bottom), bc = rgba_to_abgr(border_col);
    UVtx* v = push(6);
    for (int k = 0; k < 6; k++) {
        UVtx* q = &v[k];
        q->x = xs[k_quad[k][0]]; q->y = ys[k_quad[k][1]];
        q->u = q->v = 0;
        q->col = k_quad[k][1] ? cb : ct;
        q->lx = q->x - cx; q->ly = q->y - cy;
        q->hx = Wp / 2; q->hy = Hp / 2;
        q->radius = R; q->border = B; q->feather = F; q->mode = 0;
        q->bcol = bc;
    }
}

static void rect_common(float x, float y, float w, float h, float radius, uint32_t c00, uint32_t c10,
                        uint32_t c01, uint32_t c11, float mode, float u0, float v0, float u1, float v1) {
    float s = g_scale;
    float X = g_ox + x * s, Y = g_oy + y * s, Wp = w * s, Hp = h * s, R = radius * s;
    if (R > Wp / 2) R = Wp / 2;
    if (R > Hp / 2) R = Hp / 2;
    float cx = X + Wp / 2, cy = Y + Hp / 2;
    float xs[2] = {X - 1.5f, X + Wp + 1.5f}, ys[2] = {Y - 1.5f, Y + Hp + 1.5f};
    float us[2] = {u0, u1}, vs[2] = {v0, v1};
    uint32_t cols[2][2] = {{rgba_to_abgr(c00), rgba_to_abgr(c01)}, {rgba_to_abgr(c10), rgba_to_abgr(c11)}};
    UVtx* v = push(6);
    for (int k = 0; k < 6; k++) {
        UVtx* q = &v[k];
        memset(q, 0, sizeof *q);
        q->x = xs[k_quad[k][0]]; q->y = ys[k_quad[k][1]];
        q->u = us[k_quad[k][0]]; q->v = vs[k_quad[k][1]];
        q->col = cols[k_quad[k][0]][k_quad[k][1]];
        q->lx = q->x - cx; q->ly = q->y - cy;
        q->hx = Wp / 2; q->hy = Hp / 2;
        q->radius = R; q->mode = mode;
    }
}

void uip_rect_hgrad(float x, float y, float w, float h, float radius, uint32_t left, uint32_t right) {
    if (w > 0 && h > 0) rect_common(x, y, w, h, radius, left, right, left, right, 0, 0, 0, 0, 0);
}

// A parallelogram: the shape's distance is measured in "unslanted" coordinates (x moved back by the slant at
// that height), which are still linear across the quad, so the shader needs nothing new. (From ReFury.)
void uip_skew(float x, float y, float w, float h, float skew, uint32_t top, uint32_t bottom, float border,
              uint32_t border_col, float feather) {
    if (w <= 0 || h <= 0) return;
    const float s = g_scale;
    const float X = g_ox + x * s, Y = g_oy + y * s, Wp = w * s, Hp = h * s, B = border * s, F = feather * s;
    const float k = skew / h;                          // x moved right per unit up
    const float grow = F + 1.5f, cx = X + Wp / 2, cy = Y + Hp / 2;
    const float ys[2] = {Y - grow, Y + Hp + grow};
    const uint32_t ct = rgba_to_abgr(top), cb = rgba_to_abgr(bottom), bc = rgba_to_abgr(border_col);
    UVtx* v = push(6);
    for (int n = 0; n < 6; n++) {
        UVtx* q = &v[n];
        const int xi = k_quad[n][0], yi = k_quad[n][1];
        q->y = ys[yi];
        const float shift = k * (cy - q->y);           // this height's slant
        q->x = (xi ? X + Wp + grow * 1.5f : X - grow * 1.5f) + shift;
        q->u = q->v = 0;
        q->col = yi ? cb : ct;
        q->lx = q->x - shift - cx; q->ly = q->y - cy;
        q->hx = Wp / 2; q->hy = Hp / 2;
        q->radius = 0; q->border = B; q->feather = F; q->mode = 0;
        q->bcol = bc;
    }
}

// ---- menu art ----
// The character illustrations built at start-up from the player's own sprite ROMs (menu_art.cpp); a
// different one each time the menu opens. menu_art.png (or .jpg) next to the exe replaces them.
struct ArtTex { ID3D11Texture2D* tex; ID3D11ShaderResourceView* srv; int w, h; };
static std::vector<ArtTex> arts;
static ID3D11ShaderResourceView* art_srv;    // the one being shown
static int art_w, art_h, art_tried, art_fit, art_cur = -1;
static std::vector<int> art_bag;              // shuffled order still to show
static const GUID k_CLSID_WICImagingFactory = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
static const GUID k_IID_IWICImagingFactory = {0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};
static const GUID k_GUID_WICPixelFormat32bppPBGRA = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x10}};

static void add_art(const void* px, int w, int h) {   // premultiplied BGRA
    ArtTex a = {nullptr, nullptr, w, h};
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = {px, (UINT)w * 4, 0};
    if (SUCCEEDED(d3d_dev()->CreateTexture2D(&td, &sd, &a.tex)) &&
        SUCCEEDED(d3d_dev()->CreateShaderResourceView(a.tex, nullptr, &a.srv)))
        arts.push_back(a);
    else rel(a.tex);
}

// Reads a picture file into premultiplied BGRA.
static bool read_picture(IWICImagingFactory* wic, const std::string& p, std::vector<uint8_t>& px, int& w, int& h) {
    wchar_t wpath[MAX_PATH * 2];
    MultiByteToWideChar(CP_ACP, 0, p.c_str(), -1, wpath, MAX_PATH * 2);
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;
    if (FAILED(wic->CreateDecoderFromFilename(wpath, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)))
        return false;
    UINT uw = 0, uh = 0;
    if (SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame, k_GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                   WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(conv->GetSize(&uw, &uh)) && uw > 0 && uh > 0 && uw <= 8192 && uh <= 8192) {
        px.resize((size_t)uw * uh * 4);
        ok = SUCCEEDED(conv->CopyPixels(nullptr, uw * 4, uw * uh * 4, px.data()));
        w = (int)uw; h = (int)uh;
    }
    rel(conv); rel(frame); rel(dec);
    return ok;
}

// Sides: Bezel art (fe_d3d11.cpp): bezel.png (or .jpg) next to the game, premultiplied, so over black it can be
// drawn as it is. nullptr if there is none. (After jackiebrown098's bezel patch, GitHub issue 4.)
ID3D11ShaderResourceView* ui_d3d_load_bezel(void) {
    ID3D11ShaderResourceView* view = nullptr;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IWICImagingFactory* wic = nullptr;
    if (SUCCEEDED(CoCreateInstance(k_CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, k_IID_IWICImagingFactory, (void**)&wic))) {
        for (const char* name : {"bezel.png", "bezel.jpg"}) {
            const std::string p = fe_path(name);
            std::vector<uint8_t> px;
            int w = 0, h = 0;
            if (GetFileAttributesA(p.c_str()) == INVALID_FILE_ATTRIBUTES || !read_picture(wic, p, px, w, h)) continue;
            D3D11_TEXTURE2D_DESC td = {};
            td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd = {px.data(), (UINT)w * 4, 0};
            ID3D11Texture2D* t = nullptr;
            if (SUCCEEDED(d3d_dev()->CreateTexture2D(&td, &sd, &t))) d3d_dev()->CreateShaderResourceView(t, nullptr, &view);
            rel(t);
            fe_log(view ? "d3d11: bezel art %s (%dx%d)" : "d3d11: bezel art %s (%dx%d) could not be used", name, w, h);
            if (view) break;
        }
        rel(wic);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    if (!view) fe_log("d3d11: no bezel.png next to the game; the sides stay black");
    return view;
}

// A part of a picture (x, y, w, h), cut out.
static std::vector<uint8_t> crop(const std::vector<uint8_t>& px, int pw, int x, int y, int w, int h) {
    std::vector<uint8_t> out((size_t)w * h * 4);
    for (int r = 0; r < h; r++) memcpy(&out[(size_t)r * w * 4], &px[((size_t)(y + r) * pw + x) * 4], (size_t)w * 4);
    return out;
}

static int art_kind;     // 1 a picture of the player's own, 2 the game's logo

// The menu's art, drawn in the strip down its left side (menu.cpp draw_menu):
// - menu_art.png / .jpg: a picture of the player's own;
// - game_art_1.png, game_art_2.png, ...: see-through pictures made from the game (ReNight: menu_art.cpp), one of
//   them each time;
// - menu_logo.bmp: the game's logo alone on black, which Setup takes from the player's ROMs (video.cpp, "Menu
//   art"). The black is made see-through: a pixel's strength follows its brightest colour, nothing at 14 and
//   solid from 44 (as the menu's mockups did), and the picture is cut down to the logo;
// - menu_art.bmp, the title picture (installs from before menu_logo.bmp): the square round the logo.
static void load_art_file() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(k_CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, k_IID_IWICImagingFactory, (void**)&wic)))
        return;
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    for (const char* name : {"menu_art.png", "menu_art.jpg", "menu_art.jpeg"}) {
        const std::string p = fe_path(name);
        if (GetFileAttributesA(p.c_str()) == INVALID_FILE_ATTRIBUTES || !read_picture(wic, p, px, w, h)) continue;
        add_art(px.data(), w, h);
        if (!arts.empty()) { art_kind = 1; fe_log("ui: menu art %s (%dx%d)", p.c_str(), w, h); break; }
    }
    for (int n = 1; arts.empty() || art_kind == 3; n++) {   // pictures made from the game (game_art_N.png)
        char name[32];
        snprintf(name, sizeof name, "game_art_%d.png", n);
        const std::string p = fe_path(name);
        if (GetFileAttributesA(p.c_str()) == INVALID_FILE_ATTRIBUTES || !read_picture(wic, p, px, w, h)) break;
        add_art(px.data(), w, h);
        art_kind = 3;
        fe_log("ui: menu art %s (%dx%d)", p.c_str(), w, h);
    }
    if (art_kind == 3) art_kind = 1;   // (shown as pictures)
    if (arts.empty()) {
        const std::string p = fe_path("menu_logo.bmp");
        if (GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES && read_picture(wic, p, px, w, h)) {
            int x0 = w, y0 = h, x1 = -1, y1 = -1;
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++) {
                    uint8_t* q = &px[((size_t)y * w + x) * 4];
                    const int m = std::max({q[0], q[1], q[2]});
                    const int a = std::clamp((m - 14) * 255 / 30, 0, 255);
                    for (int c = 0; c < 3; c++) q[c] = (uint8_t)(q[c] * a / 255);
                    q[3] = (uint8_t)a;
                    if (a) { x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y); }
                }
            if (x1 > x0 + 16 && y1 > y0 + 16) {
                add_art(crop(px, w, x0, y0, x1 - x0 + 1, y1 - y0 + 1).data(), x1 - x0 + 1, y1 - y0 + 1);
                if (!arts.empty()) { art_kind = 2; fe_log("ui: menu art: the logo from %s", p.c_str()); }
            }
        }
    }
    if (arts.empty()) {
        const std::string p = fe_path("menu_art.bmp");
        if (GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES && read_picture(wic, p, px, w, h) &&
            w == 512 && h == 448) {
            add_art(crop(px, w, 30, 40, 420, 275).data(), 420, 275);    // (the logo spans about x 40-445, y 50-300)
            if (!arts.empty()) { art_kind = 2; fe_log("ui: menu art: the logo cut from %s", p.c_str()); }
        }
    }
    wic->Release();
}

static void show_art(int i) {
    art_cur = i;
    art_srv = arts[i].srv; art_w = arts[i].w; art_h = arts[i].h;
}

static void load_art() {
    art_tried = 1;
    load_art_file();
    art_fit = 0;
    if (arts.empty()) return;
    if (art_cur >= 0 && art_cur < (int)arts.size()) show_art(art_cur);   // after a device reset: keep it
    else uip_art_next();
}

void uip_art_next(void) {
    if (!art_tried) { if (d3d_dev()) load_art(); return; }
    if (arts.empty()) return;
    static std::mt19937 rng(GetTickCount());
    if (art_bag.empty()) {       // a new shuffled round, never starting with the one just shown
        for (int i = 0; i < (int)arts.size(); i++) art_bag.push_back(i);
        std::shuffle(art_bag.begin(), art_bag.end(), rng);
        if (art_bag.size() > 1 && art_bag.back() == art_cur) std::swap(art_bag.front(), art_bag.back());
    }
    int i = art_bag.back();
    art_bag.pop_back();
    show_art(i);
}

int uip_art_available(void) {
    if (!art_tried && d3d_dev()) load_art();
    return art_srv ? art_kind : 0;
}

float uip_art_aspect(void) { return art_srv && art_h ? (float)art_w / (float)art_h : 1; }

// The art in the strip's colours, cut off at the strip's slanted edge (from ReFury): pixel-shader mode 4 maps its
// brightness from `dark` to `light`, and drops what lies outside the slanted rectangle.
void uip_art_toned(float x, float y, float h, float alpha, uint32_t dark, uint32_t light,
                   float cx, float cy, float cw, float ch, float cskew) {
    if (!art_srv || h <= 0 || cw <= 0 || ch <= 0) return;
    const float w = h * (float)art_w / (float)art_h, s = g_scale;
    const float CX = g_ox + (cx + cw / 2) * s, CY = g_oy + (cy + ch / 2) * s, HX = cw * s / 2, HY = ch * s / 2;
    const float k = cskew / ch;
    const float xs[3] = {0, 0.40f, 1}, xa[3] = {0, 1, 1};          // see-through at the left end
    const float ys[3] = {0, 0.78f, 1}, ya[3] = {1, 1, 0};          // and along the bottom
    const uint32_t dk = rgba_to_abgr(dark | 0xFFu), lt = rgba_to_abgr(light | 0xFFu);
    for (int i = 0; i < 2; i++)
        for (int j = 0; j < 2; j++) {
            UVtx* v = push(6);
            for (int n = 0; n < 6; n++) {
                UVtx* q = &v[n];
                const int a = k_quad[n][0], b = k_quad[n][1];
                const float fx = xs[i + a], fy = ys[j + b];
                q->x = g_ox + (x + fx * w) * s; q->y = g_oy + (y + fy * h) * s;
                q->u = fx; q->v = fy;
                const uint32_t al = (uint32_t)(alpha * xa[i + a] * ya[j + b] * 255.0f + 0.5f);
                q->col = (dk & 0x00FFFFFFu) | (al << 24);
                q->bcol = lt;
                q->lx = q->x - k * (CY - q->y) - CX; q->ly = q->y - CY;
                q->hx = HX; q->hy = HY;
                q->radius = 0; q->border = 0; q->feather = 0; q->mode = 4;
            }
        }
}

void uip_art(float x, float y, float w, float h, float radius, float alpha) {
    if (!art_srv || w <= 0 || h <= 0) return;
    uint32_t c = 0xFFFFFF00u | (uint32_t)(alpha * 255.0f + 0.5f);
    float ra = w / h, ia = (float)art_w / (float)art_h;
    if (art_fit) {
        // a portrait: whole, full height, against the right-hand edge (cropped on the left if wider)
        float pw = h * ia;
        if (pw <= w) rect_common(x + w - pw, y, pw, h, radius, c, c, c, c, 2, 0, 0, 1, 1);
        else rect_common(x, y, w, h, radius, c, c, c, c, 2, 1 - w / pw, 0, 1, 1);
        return;
    }
    // cover: crop the image to the rectangle's shape, keeping the right-hand side (where the subject is)
    float u0 = 0, u1 = 1, v0 = 0, v1 = 1;
    if (ia > ra) { float keep = ra / ia; u0 = 1 - keep; }
    else { float keep = ia / ra; v0 = (1 - keep) / 2; v1 = v0 + keep; }
    rect_common(x, y, w, h, radius, c, c, c, c, 2, u0, v0, u1, v1);
}

static int utf8_next(const char** p) {
    // never steps past the terminating zero, even in a sequence cut short
    const unsigned char* s = (const unsigned char*)*p;
    int c = *s++, more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (more) c &= more == 3 ? 7 : more == 2 ? 15 : 31;
    for (; more > 0; more--) {
        if ((*s & 0xC0) != 0x80) { c = '?'; break; }
        c = (c << 6) | (*s++ & 63);
    }
    *p = (const char*)s;
    return c;
}

float uip_text_w(int font, const char* s) {
    Font* f = &g_fonts[font];
    float w = 0;
    while (*s) w += glyph_for(f, utf8_next(&s))->adv;
    return w / g_font_scale;
}

// ---- the filter preview card ----
// An upright picture (made by fe_d3d11.cpp at exactly the card's size in pixels) cut off along the card's
// slanted outline, as uip_art_toned is (mode 5: the same shape test, the picture as it is). From ReFury 0.1.10.
static int g_prev_w, g_prev_h, g_prev_drawn_w, g_prev_drawn_h;
void uip_preview(float x, float y, float w, float h, float skew, float alpha) {
    if (w <= 0 || h <= 0) return;
    const float s = g_scale;
    const float X0 = g_ox + (x - fabsf(skew) / 2) * s, X1 = g_ox + (x + w + fabsf(skew) / 2) * s;
    const float Y0 = g_oy + y * s, Y1 = g_oy + (y + h) * s;
    g_prev_drawn_w = (int)(X1 - X0 + 0.5f); g_prev_drawn_h = (int)(Y1 - Y0 + 0.5f);
    const float CX = g_ox + (x + w / 2) * s, CY = g_oy + (y + h / 2) * s, HX = w * s / 2, HY = h * s / 2, k = skew / h;
    const uint32_t c = 0xFFFFFF00u | (uint32_t)(alpha * 255.0f + 0.5f);
    const float xs[2] = {X0 - 1.5f, X1 + 1.5f}, ys[2] = {Y0 - 1.5f, Y1 + 1.5f};
    UVtx* v = push(6);
    for (int n = 0; n < 6; n++) {
        UVtx* q = &v[n];
        memset(q, 0, sizeof *q);
        q->x = xs[k_quad[n][0]]; q->y = ys[k_quad[n][1]];
        q->u = (q->x - X0) / (X1 - X0); q->v = (q->y - Y0) / (Y1 - Y0);
        q->col = rgba_to_abgr(c);
        q->lx = q->x - k * (CY - q->y) - CX; q->ly = q->y - CY;
        q->hx = HX; q->hy = HY;
        q->mode = 5;
    }
}
void ui_d3d_preview_size(int* w, int* h) { *w = g_prev_w; *h = g_prev_h; }

float uip_line_h(int font) { return g_fonts[font].line_h / g_font_scale; }

void uip_text(float x, float y, int font, uint32_t col, const char* s) {
    Font* f = &g_fonts[font];
    float px = floorf(g_ox + x * g_scale + 0.5f), py = floorf(g_oy + y * g_scale + 0.5f);
    uint32_t c = rgba_to_abgr(col);
    while (*s) {
        Glyph* g = glyph_for(f, utf8_next(&s));
        if (g->w > 0) {
            float x0 = px + g->xoff, y0 = py, x1 = x0 + g->w, y1 = y0 + g->h;
            float xs[2] = {x0, x1}, ys[2] = {y0, y1}, us[2] = {g->u0, g->u1}, vs[2] = {g->v0, g->v1};
            UVtx* v = push(6);
            for (int k = 0; k < 6; k++) {
                memset(&v[k], 0, sizeof v[k]);
                v[k].x = xs[k_quad[k][0]]; v[k].y = ys[k_quad[k][1]];
                v[k].u = us[k_quad[k][0]]; v[k].v = vs[k_quad[k][1]];
                v[k].col = c; v[k].mode = 1;
            }
        }
        px += g->adv;
    }
}

// ---------------------------------------------------------------- GPU objects
static ID3D11VertexShader* uvs;
static ID3D11PixelShader* ups;
static ID3D11InputLayout* ulayout;
static ID3D11Buffer *ubuf, *ucb;
static int ubuf_cap;
static ID3D11BlendState* ublend;
static ID3D11SamplerState* usamp;
static int g_ui_failed;
int ui_d3d_failed(void) { return g_ui_failed; }

// ---- save state pictures ----
// One texture holds them all (THUMB_CELLS cells of THUMB_W x THUMB_H, 3 across), kept on the CPU as well so a
// device reset only has to upload it again.
static std::vector<uint8_t> thumb_px(THUMB_ATLAS_W * THUMB_ATLAS_H * 4);
static int thumb_w[THUMB_CELLS], thumb_h[THUMB_CELLS], thumb_dirty = 1;
static ID3D11Texture2D* thumb_tex;
static ID3D11ShaderResourceView* thumb_srv;

void uip_thumb_set(int cell, const uint8_t* bgr, int w, int h) {
    if (cell < 0 || cell >= THUMB_CELLS) return;
    if (!bgr || w <= 0 || h <= 0) { thumb_w[cell] = thumb_h[cell] = 0; return; }
    if (w > THUMB_W) w = THUMB_W;
    if (h > THUMB_H) h = THUMB_H;
    const int cx = (cell % 3) * THUMB_W, cy = (cell / 3) * THUMB_H;
    for (int y = 0; y < h; y++) {
        uint8_t* d = &thumb_px[((size_t)(cy + y) * THUMB_ATLAS_W + cx) * 4];
        const uint8_t* src = bgr + (size_t)y * w * 3;
        for (int x = 0; x < w; x++) { d[x * 4] = src[x * 3]; d[x * 4 + 1] = src[x * 3 + 1]; d[x * 4 + 2] = src[x * 3 + 2]; d[x * 4 + 3] = 255; }
    }
    thumb_w[cell] = w; thumb_h[cell] = h;
    thumb_dirty = 1;
}

int uip_thumb_aspect_x1000(int cell) {
    return cell >= 0 && cell < THUMB_CELLS && thumb_h[cell] ? thumb_w[cell] * 1000 / thumb_h[cell] : 0;
}

void uip_thumb(int cell, float x, float y, float w, float h, float radius, float alpha) {
    if (cell < 0 || cell >= THUMB_CELLS || !thumb_w[cell] || w <= 0 || h <= 0) return;
    const uint32_t c = 0xFFFFFF00u | (uint32_t)(alpha * 255.0f + 0.5f);
    // (half a texel in from the cell's edges, so the linear filter doesn't pick up the next cell)
    const float u0 = ((cell % 3) * THUMB_W + 0.5f) / THUMB_ATLAS_W, v0 = ((cell / 3) * THUMB_H + 0.5f) / THUMB_ATLAS_H;
    const float u1 = u0 + (thumb_w[cell] - 1.0f) / THUMB_ATLAS_W, v1 = v0 + (thumb_h[cell] - 1.0f) / THUMB_ATLAS_H;
    rect_common(x, y, w, h, radius, c, c, c, c, 3, u0, v0, u1, v1);
}

static void thumb_upload() {
    if (!thumb_tex) {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = THUMB_ATLAS_W; td.Height = THUMB_ATLAS_H; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(d3d_dev()->CreateTexture2D(&td, nullptr, &thumb_tex)) ||
            FAILED(d3d_dev()->CreateShaderResourceView(thumb_tex, nullptr, &thumb_srv))) { rel(thumb_tex); return; }
        thumb_dirty = 1;
    }
    if (thumb_dirty) {
        d3d_ctx()->UpdateSubresource(thumb_tex, 0, nullptr, thumb_px.data(), THUMB_ATLAS_W * 4, 0);
        thumb_dirty = 0;
    }
}

static const char k_ui_shader[] =
    "cbuffer C : register(b0) { float2 screen; float2 pad; };\n"
    "Texture2D<float> atlas : register(t0); SamplerState s0 : register(s0); Texture2D art : register(t1);\n"
    "Texture2D thumbs : register(t2); Texture2D prev : register(t3);\n"
    "struct VI { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; float2 lp : TEXCOORD1;\n"
    "            float2 hs : TEXCOORD2; float4 prm : TEXCOORD3; float4 bcol : COLOR1; };\n"
    "struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; float2 lp : TEXCOORD1;\n"
    "            nointerpolation float2 hs : TEXCOORD2; nointerpolation float4 prm : TEXCOORD3; nointerpolation float4 bcol : COLOR1; };\n"
    "VO vs(VI i) { VO o; o.pos = float4(i.pos.x / screen.x * 2 - 1, 1 - i.pos.y / screen.y * 2, 0, 1);\n"
    "  o.uv = i.uv; o.col = i.col; o.lp = i.lp; o.hs = i.hs; o.prm = i.prm; o.bcol = i.bcol; return o; }\n"
    "float sdbox(float2 p, float2 b, float r) { float2 q = abs(p) - b + r; return length(max(q, 0)) + min(max(q.x, q.y), 0) - r; }\n"
    "float4 ps(VO i) : SV_Target {\n"
    "  if (i.prm.w > 0.5 && i.prm.w < 1.5) { float a = atlas.Sample(s0, i.uv) * i.col.a; return float4(i.col.rgb * a, a); }\n"
    "  if (i.prm.w > 4.5) { float d5 = sdbox(i.lp, i.hs, 0); float cv5 = (1 - smoothstep(-0.7, 0.7, d5)) * i.col.a;\n"
    "    return float4(prev.Sample(s0, i.uv).rgb * cv5, cv5); }\n"
    "  if (i.prm.w > 3.5) { float d4 = sdbox(i.lp, i.hs, 0); float cv = 1 - smoothstep(-0.7, 0.7, d4);\n"
    "    float4 t = art.Sample(s0, i.uv); float L = dot(t.rgb / max(t.a, 0.0001), float3(0.299, 0.587, 0.114));\n"
    "    float a4 = cv * i.col.a * t.a; return float4(lerp(i.col.rgb, i.bcol.rgb, saturate(L * 1.15)) * a4, a4); }\n"
    "  if (i.prm.w > 1.5) { float d2 = sdbox(i.lp, i.hs, i.prm.x); float cov = 1 - smoothstep(-0.7, 0.7, d2);\n"
    "    float4 t = i.prm.w > 2.5 ? thumbs.Sample(s0, i.uv) : art.Sample(s0, i.uv); float a = cov * i.col.a; return t * a; }\n"
    "  float d = sdbox(i.lp, i.hs, i.prm.x);\n"
    "  float aa = max(i.prm.z, 0.7);\n"
    "  float cover = 1 - smoothstep(-aa, aa, d);\n"
    "  float4 c = i.col;\n"
    "  if (i.prm.y > 0) {\n"
    "    float bd = abs(d + i.prm.y * 0.5) - i.prm.y * 0.5;\n"
    "    float bm = (1 - smoothstep(-0.7, 0.7, bd)) * i.bcol.a;\n"
    "    c.rgb = lerp(c.rgb * c.a, i.bcol.rgb, bm); c.a = bm + c.a * (1 - bm);\n"
    "    if (c.a > 0) c.rgb /= c.a;\n"
    "  }\n"
    "  float a = c.a * cover; return float4(c.rgb * a, a); }\n";

static int ui_init_gpu() {
    ID3D11Device* dev = d3d_dev();
    D3DCompileFn compile = d3d_compiler();
    if (!dev || !compile) return 0;
    ID3DBlob *vb = nullptr, *pb = nullptr, *err = nullptr;
    if (FAILED(compile(k_ui_shader, sizeof k_ui_shader - 1, "ui", nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vb, &err)) ||
        FAILED(compile(k_ui_shader, sizeof k_ui_shader - 1, "ui", nullptr, nullptr, "ps", "ps_4_0", 0, 0, &pb, &err))) {
        if (err) { fe_log("ui: shader: %s", (const char*)err->GetBufferPointer()); err->Release(); }
        rel(vb);
        return 0;
    }
    dev->CreateVertexShader(vb->GetBufferPointer(), vb->GetBufferSize(), nullptr, &uvs);
    dev->CreatePixelShader(pb->GetBufferPointer(), pb->GetBufferSize(), nullptr, &ups);
    D3D11_INPUT_ELEMENT_DESC el[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 52, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    dev->CreateInputLayout(el, 7, vb->GetBufferPointer(), vb->GetBufferSize(), &ulayout);
    rel(vb); rel(pb);
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = 16; bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    dev->CreateBuffer(&bd, nullptr, &ucb);
    D3D11_BLEND_DESC b = {};
    b.RenderTarget[0].BlendEnable = TRUE;
    b.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE; b.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    b.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    b.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; b.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    b.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    b.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    dev->CreateBlendState(&b, &ublend);
    D3D11_SAMPLER_DESC sm = {};
    sm.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sm.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&sm, &usamp);
    return uvs && ups && ulayout && ucb && ublend && usamp;
}

void ui_d3d_release(void) {
    rel(uvs); rel(ups); rel(ulayout); rel(ubuf); rel(ucb); rel(ublend); rel(usamp);
    rel(atlas_srv); rel(atlas_tex);
    rel(thumb_srv); rel(thumb_tex);
    for (ArtTex& t : arts) { rel(t.srv); rel(t.tex); }
    arts.clear();
    art_bag.clear();
    art_srv = nullptr;
    art_tried = 0;
    ubuf_cap = 0;
    g_font_scale = 0;
}

// Draw the overlay UI on top of the current render target (the window's back buffer).
void ui_d3d_render(int w, int h) {
    if (g_ui_failed || w <= 0 || h <= 0) return;
    if (!uvs && !ui_init_gpu()) { g_ui_failed = 1; fe_log("ui: overlay unavailable"); return; }
    float scale = (float)h / 1080.0f;
    if (fabsf(scale - g_font_scale) > 0.001f && !build_atlas(scale)) { g_ui_failed = 1; return; }
    g_scale = scale; g_ox = 0; g_oy = 0;
    uv_n = 0;
    g_prev_drawn_w = g_prev_drawn_h = 0;
    ui_draw((float)w / scale, 1080.0f, g_ui_fps);
    g_prev_w = g_prev_drawn_w; g_prev_h = g_prev_drawn_h;     // (for the next frame's picture)
    if (!uv_n) return;
    ID3D11DeviceContext* ctx = d3d_ctx();
    if (uv_n > ubuf_cap) {
        rel(ubuf);
        ubuf_cap = uv_n * 2;
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = (UINT)(sizeof(UVtx) * (size_t)ubuf_cap); bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(d3d_dev()->CreateBuffer(&bd, nullptr, &ubuf))) { ubuf = nullptr; ubuf_cap = 0; return; }
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(ubuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, uv_list, sizeof(UVtx) * (size_t)uv_n);
    ctx->Unmap(ubuf, 0);
    if (SUCCEEDED(ctx->Map(ucb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float* f = (float*)m.pData;
        f[0] = (float)w; f[1] = (float)h; f[2] = f[3] = 0;
        ctx->Unmap(ucb, 0);
    }
    D3D11_VIEWPORT vp = {0, 0, (FLOAT)w, (FLOAT)h, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(nullptr);
    UINT stride = sizeof(UVtx), offset = 0;
    ctx->IASetVertexBuffers(0, 1, &ubuf, &stride, &offset);
    ctx->IASetInputLayout(ulayout);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(uvs, nullptr, 0);
    ctx->PSSetShader(ups, nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &ucb);
    thumb_upload();
    ID3D11ShaderResourceView* srvs[4] = {atlas_srv, art_srv, thumb_srv, d3d_preview_srv()};
    ctx->PSSetShaderResources(0, 4, srvs);
    ctx->PSSetSamplers(0, 1, &usamp);
    ctx->OMSetBlendState(ublend, nullptr, 0xFFFFFFFF);
    ctx->Draw((UINT)uv_n, 0);
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    ID3D11ShaderResourceView* none[4] = {};
    ctx->PSSetShaderResources(0, 4, none);         // (the preview's picture is drawn into next frame)
}
