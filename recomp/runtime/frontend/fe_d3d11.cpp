// Direct3D 11 presenter: uploads the arcade picture (ARCADE_W x ARCADE_H) to a texture and draws it with a flip-model swap
// chain into the 4:3 (or stretched / whole-number) area of the window, with the screen filter, the
// darkened + blurred backdrop behind the menu, and the overlay UI on top.
// A high-resolution renderer can draw the picture area instead (hd_hook.h).
// Falls back to GDI (fe_window.cpp) if anything here fails.
//
// Adapted from ReLayer (port/pc/video_d3d11.c), Copyright (c) 2026 The ReLayer project, MIT License
// (see LICENSE-ReLayer.txt in this folder). Converted to C++ and given the hd_hook.h entry point.
#include "fe_internal.h"
#include "../product.h"
#include "hd_hook.h"
#include "settings.h"
#include <dxgi1_2.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

bool video_picture_has_3d(void);   // video.cpp: false when this frame's picture was made without its 3D

static ID3D11Device* dev;
static ID3D11DeviceContext* ctx;
static IDXGISwapChain1* swap;
static ID3D11RenderTargetView* rtv;
static ID3D11Texture2D* back_tex;            // the swap chain's buffer 0 (for the post pass after the HD hook)
static ID3D11Texture2D* tex;                 // the software picture
static ID3D11ShaderResourceView* srv;
static ID3D11Texture2D* scratch;             // copy of the picture area drawn by the HD hook
static ID3D11ShaderResourceView* scratch_srv;
static int scratch_w, scratch_h;
static ID3D11VertexShader* vs;
static ID3D11PixelShader* ps;
static ID3D11SamplerState *samp, *samp_linear;
static D3DCompileFn g_compile;
static ID3D11Buffer* blit_cb;
float g_blit_dim, g_blit_blur, g_blit_scan;
int g_blit_smooth;
int g_blit_crt;
static const char* g_save_backbuffer;
void d3d_request_backbuffer_save(const char* path) { g_save_backbuffer = path; }
static int tex_w, tex_h, buf_w, buf_h;
static int g_need_resize;
static HWND wnd;
static UINT sync_interval;
static HdDrawFn g_hd_draw;
static ID3D11Texture2D* prev_tex;            // the filter preview card's picture (uip_preview), its size in pixels
static ID3D11RenderTargetView* prev_rtv;
static ID3D11ShaderResourceView* prev_srv;
static int prev_w, prev_h;

template <class T> static void rel(T*& p) { if (p) { p->Release(); p = nullptr; } }

// Final picture: optional backdrop (darken + blur + desaturate behind the menu) and scanline filter.
// texel is one arcade pixel in uv units (1/ARCADE_W, 1/ARCADE_H), whatever the source texture's size.
//
// CRT (crt > 0; our own, in the manner of Timothy Lottes' public-domain CRT shader): the arcade monitor's visible
// lines as beams with a soft gaussian edge, so bright lines swell and the gaps between them darken;
// a slight glow of the neighbourhood; an aperture-grille pattern of red, green and blue stripes on the screen's
// own pixels; worked in linear light (colour squared) and back. crt = 2 also bends the picture as a tube's
// glass does (crt_warp in fe_internal.h: the mouse uses the same formula), with rounded, shaded corners.
static const char k_shader[] =
    "Texture2D t0 : register(t0); SamplerState s0 : register(s0); SamplerState s1 : register(s1);\n"
    "cbuffer B : register(b0) { float dim; float blur; float scan; float lines; float2 texel; float crt; float pad; };\n"
    "struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
    "V vs(uint id : SV_VertexID) { V o; float2 uv = float2((id << 1) & 2, id & 2);\n"
    "  o.uv = uv; o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
    "float2 warp(float2 uv) { float2 d = uv * 2 - 1; d *= float2(1 + d.y * d.y * 0.031, 1 + d.x * d.x * 0.041); return d * 0.5 + 0.5; }\n"
    "float3 lin(float2 uv) { float3 c = t0.Sample(s1, uv).rgb; return c * c; }\n"
    "float3 crt_colour(float4 pos, float2 uv) {\n"
    "  float y = uv.y * lines - 0.5, fy = frac(y), yc = floor(y);\n"
    "  float3 a = lin(float2(uv.x, (yc + 0.5) / lines)), b = lin(float2(uv.x, (yc + 1.5) / lines));\n"
    "  float3 col = a * exp2(-8.0 * fy * fy) + b * exp2(-8.0 * (1 - fy) * (1 - fy));\n"
    "  float3 glow = 0; [unroll] for (int k = -2; k <= 2; k++) [unroll] for (int j = -1; j <= 1; j++)\n"
    "    glow += lin(uv + float2(k * 2, j * 2) * texel);\n"
    "  col += glow * (0.16 / 15.0);\n"
    "  float m = fmod(floor(pos.x), 3.0);\n"
    "  float3 mask = float3(0.72, 0.72, 0.72);\n"
    "  if (m < 0.5) mask.r = 1.12; else if (m < 1.5) mask.g = 1.12; else mask.b = 1.12;\n"
    "  col *= mask * 1.38;\n"
    "  return sqrt(max(col, 0)); }\n"
    "float4 ps(V i) : SV_Target {\n"
    "  float3 c;\n"
    "  if (crt > 0) {\n"
    "    float2 uv = crt > 1.5 ? warp(i.uv) : i.uv;\n"
    "    if (uv.x < 0 || uv.y < 0 || uv.x > 1 || uv.y > 1) return float4(0, 0, 0, 1);\n"
    "    c = crt_colour(i.pos, uv);\n"
    "    if (crt > 1.5) { float2 e = min(uv, 1 - uv) * float2(4.0 / 3.0, 1);\n"
    "      c *= saturate(min(e.x, e.y) * 40); float2 d = uv * 2 - 1; c *= 1 - 0.12 * dot(d, d); }\n"
    "  } else c = t0.Sample(s0, i.uv).rgb;\n"
    "  if (blur > 0) { float3 acc = 0; [unroll] for (int y = -3; y <= 3; y++) [unroll] for (int x = -3; x <= 3; x++)\n"
    "      acc += t0.Sample(s1, i.uv + float2(x, y) * texel * 2.5).rgb;\n"
    "    c = lerp(c, acc / 49.0, blur); }\n"
    "  if (scan > 0) { float k = abs(sin(i.uv.y * lines * 3.14159265)); c *= lerp(1.0, 0.72 + 0.36 * k, scan); }\n"
    "  float g = dot(c, float3(0.299, 0.587, 0.114));\n"
    "  c = lerp(c, g.xxx, dim * 0.5); c *= 1 - dim * 0.55;\n"
    "  return float4(c, 1); }\n";

ID3D11ShaderResourceView* d3d_preview_srv(void) { return prev_srv; }

static void release_views() {
    rel(srv); rel(tex); rel(scratch_srv); rel(scratch); rel(rtv); rel(back_tex);
    rel(prev_srv); rel(prev_rtv); rel(prev_tex); prev_w = prev_h = 0;
    tex_w = tex_h = scratch_w = scratch_h = 0;
}

static ID3D11RasterizerState* clip_rs;        // Sides: drawing only beside the picture (scissor on)
static ID3D11ShaderResourceView* bezel_srv;   // Sides: Bezel art, loaded the first time it's wanted
static int bezel_tried;
static ID3D11Texture2D* sides_tex;            // Sides: Blurred picture, the picture shrunk to a few pixels first
static ID3D11RenderTargetView* sides_rtv;
static ID3D11ShaderResourceView* sides_srv;
static float g_texel_scale = 1.0f;            // the blur's reach: 1 = the menu backdrop's
static const D3D11_RECT* g_clip;              // draw_picture: only inside these rectangles, if set
static int g_nclip;
static ID3D11Texture2D* white_tex;            // the light-gun border's colour (draw_gun_border)
static ID3D11ShaderResourceView* white_srv;
static void release_all() {
    // unbind everything and flush, or the swap chain's destruction is deferred and a new one for the same
    // window is refused (E_ACCESSDENIED)
    if (ctx) { ctx->ClearState(); ctx->Flush(); }
    release_views();
    rel(samp); rel(samp_linear);
    ui_d3d_release();
    rel(blit_cb); rel(ps); rel(vs);
    rel(white_srv); rel(white_tex);
    rel(clip_rs); rel(bezel_srv); bezel_tried = 0;
    rel(sides_srv); rel(sides_rtv); rel(sides_tex);
    if (swap) { swap->SetFullscreenState(FALSE, nullptr); rel(swap); }   // never release it full screen
    if (ctx) { ctx->ClearState(); ctx->Flush(); }
    rel(ctx); rel(dev);
}

void d3d_shutdown(void) {
    if (swap) swap->SetFullscreenState(FALSE, nullptr);
    release_all();
}

static int make_rtv() {
    if (FAILED(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back_tex))) return 0;
    return SUCCEEDED(dev->CreateRenderTargetView(back_tex, nullptr, &rtv));
}

static int create_swapchain(IDXGIFactory2* factory) {
    RECT cr;
    GetClientRect(wnd, &cr);
    buf_w = cr.right > 0 ? cr.right : 640;
    buf_h = cr.bottom > 0 ? cr.bottom : 480;
    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = (UINT)buf_w;
    sd.Height = (UINT)buf_h;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;           // Windows 10+
    HRESULT hr = factory->CreateSwapChainForHwnd(dev, wnd, &sd, nullptr, nullptr, &swap);
    if (FAILED(hr)) {
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;    // Windows 8
        hr = factory->CreateSwapChainForHwnd(dev, wnd, &sd, nullptr, nullptr, &swap);
    }
    factory->MakeWindowAssociation(wnd, DXGI_MWA_NO_ALT_ENTER);
    if (FAILED(hr) || !make_rtv()) { fe_log("d3d11: swap chain failed (%08lX)", (unsigned long)hr); return 0; }
    fe_log("d3d11: %s swap chain %dx%d", sd.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD ? "flip-discard" : "flip-sequential",
           buf_w, buf_h);
    return 1;
}

static int recreate_swapchain() {
    IDXGIDevice1* dxdev = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory2* factory = nullptr;
    int ok = 0;
    ctx->ClearState();
    release_views();
    if (swap) { swap->SetFullscreenState(FALSE, nullptr); rel(swap); }
    ctx->Flush();
    if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice1), (void**)&dxdev)) &&
        SUCCEEDED(dxdev->GetAdapter(&adapter)) &&
        SUCCEEDED(adapter->GetParent(__uuidof(IDXGIFactory2), (void**)&factory)))
        ok = create_swapchain(factory);
    rel(factory); rel(adapter); rel(dxdev);
    return ok;
}

static int compile(D3DCompileFn fn, const char* entry, const char* target, ID3DBlob** out) {
    ID3DBlob* err = nullptr;
    HRESULT hr = fn(k_shader, sizeof k_shader - 1, "present", nullptr, nullptr, entry, target, 0, 0, out, &err);
    if (err) { fe_log("d3d11: shader %s: %s", entry, (const char*)err->GetBufferPointer()); err->Release(); }
    return SUCCEEDED(hr);
}

// ---- graphics cards ----
#define MAX_GPUS 8
static char g_gpu_names[MAX_GPUS][400];
static int g_ngpus, g_gpu_listed;
static IDXGIAdapter1* g_gpus[MAX_GPUS];
static SIZE_T g_gpu_vram[MAX_GPUS];

static void list_gpus() {
    if (g_gpu_listed) return;
    g_gpu_listed = 1;
    IDXGIFactory1* f = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) return;
    IDXGIAdapter1* a = nullptr;
    for (UINT i = 0; g_ngpus < MAX_GPUS && f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, g_gpu_names[g_ngpus], sizeof g_gpu_names[0], nullptr, nullptr);
            g_gpu_vram[g_ngpus] = d.DedicatedVideoMemory;
            g_gpus[g_ngpus++] = a;
        } else {
            a->Release();
        }
    }
    f->Release();
}
int d3d_gpu_count(void) { list_gpus(); return g_ngpus; }
const char* d3d_gpu_name(int i) { list_gpus(); return i >= 0 && i < g_ngpus ? g_gpu_names[i] : "?"; }

int d3d_init(HWND hwnd, int refresh_hz, int gpu) {
    (void)refresh_hz;              // pacing is chosen by the window layer (video_set_pacing)
    wnd = hwnd;
    // which graphics card: the chosen one, or automatically the one with the most video memory (on laptops
    // that is the dedicated GPU rather than the integrated one)
    list_gpus();
    IDXGIAdapter* chosen = nullptr;
    if (gpu >= 1 && gpu <= g_ngpus) chosen = g_gpus[gpu - 1];
    else if (g_ngpus > 0) {
        int best = 0;
        for (int i = 1; i < g_ngpus; i++) if (g_gpu_vram[i] > g_gpu_vram[best]) best = i;
        chosen = g_gpus[best];
    }
    HMODULE comp = LoadLibraryA("d3dcompiler_47.dll");
    D3DCompileFn d3dcompile = comp ? (D3DCompileFn)(void*)GetProcAddress(comp, "D3DCompile") : nullptr;
    g_compile = d3dcompile;
    if (!d3dcompile) { fe_log("d3d11: d3dcompiler_47.dll not found"); return 0; }

    D3D_FEATURE_LEVEL want[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    if (getenv("RENIGHT_FORCE_WARP") ||
        (FAILED(D3D11CreateDevice(chosen, chosen ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, want, 3,
                                  D3D11_SDK_VERSION, &dev, nullptr, &ctx)) &&
         FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, want, 3, D3D11_SDK_VERSION, &dev, nullptr, &ctx)))) {
        // no usable graphics card (old driver, virtual machine...): Windows' own software Direct3D still shows
        // the game and the menu
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, want, 3, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) {
            fe_log("d3d11: no hardware device, and no software (WARP) device either");
            return 0;
        }
        fe_log("d3d11: no usable graphics card; using Windows' software renderer (WARP)");
    }
    IDXGIDevice1* dxdev = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory2* factory = nullptr;
    if (FAILED(dev->QueryInterface(__uuidof(IDXGIDevice1), (void**)&dxdev)) ||
        FAILED(dxdev->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(__uuidof(IDXGIFactory2), (void**)&factory))) {
        fe_log("d3d11: DXGI 1.2 not available");
        rel(adapter); rel(dxdev);
        release_all();
        return 0;
    }
    {
        DXGI_ADAPTER_DESC ad;
        if (SUCCEEDED(adapter->GetDesc(&ad))) {
            char name[400];
            WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, name, sizeof name, nullptr, nullptr);
            fe_log("d3d11: graphics adapter: %s", name);
        }
    }
    // one frame may wait in the queue: absorbs an occasional slow frame, costs at most one frame of lag
    dxdev->SetMaximumFrameLatency(2);

    int made = create_swapchain(factory);
    rel(factory); rel(adapter); rel(dxdev);
    if (!made) { release_all(); return 0; }

    ID3DBlob *vb = nullptr, *pb = nullptr;
    if (!compile(d3dcompile, "vs", "vs_4_0", &vb) || !compile(d3dcompile, "ps", "ps_4_0", &pb)) {
        rel(vb);
        release_all();
        return 0;
    }
    dev->CreateVertexShader(vb->GetBufferPointer(), vb->GetBufferSize(), nullptr, &vs);
    dev->CreatePixelShader(pb->GetBufferPointer(), pb->GetBufferSize(), nullptr, &ps);
    rel(vb); rel(pb);

    D3D11_SAMPLER_DESC smp = {};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;               // sharp pixels
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&smp, &samp);
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;              // smooth filter, blur
    dev->CreateSamplerState(&smp, &samp_linear);
    if (!vs || !ps || !samp || !samp_linear) { release_all(); return 0; }
    sync_interval = 0;
    return 1;
}

void d3d_set_sync(int interval) { sync_interval = (UINT)(interval < 0 ? 0 : interval > 4 ? 4 : interval); }
int d3d_vsync(void) { return swap && sync_interval; }

int d3d_set_exclusive(int on, HMONITOR monitor) {
    if (!swap) return 0;
    if (!on) { swap->SetFullscreenState(FALSE, nullptr); g_need_resize = 1; return 1; }
    IDXGIDevice* dx = nullptr;
    IDXGIAdapter* ad = nullptr;
    IDXGIOutput *out = nullptr, *match = nullptr;
    if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dx)) && SUCCEEDED(dx->GetAdapter(&ad))) {
        for (UINT i = 0; ad->EnumOutputs(i, &out) != DXGI_ERROR_NOT_FOUND; i++) {
            DXGI_OUTPUT_DESC d;
            if (!match && SUCCEEDED(out->GetDesc(&d)) && d.Monitor == monitor) { match = out; continue; }
            out->Release();
        }
    }
    HRESULT hr = swap->SetFullscreenState(TRUE, match);
    rel(match); rel(ad); rel(dx);
    if (FAILED(hr)) { fe_log("d3d11: exclusive full screen refused (%08lX)", (unsigned long)hr); return 0; }
    g_need_resize = 1;             // DXGI requires ResizeBuffers after a full-screen change, or Present fails
    return 1;
}

static int ensure_texture(ID3D11Texture2D*& t, ID3D11ShaderResourceView*& v, int& tw, int& th, int w, int h, bool dynamic) {
    if (t && tw == w && th == h) return 1;
    rel(v); rel(t);
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = dynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = dynamic ? D3D11_CPU_ACCESS_WRITE : 0;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &t))) return 0;
    if (FAILED(dev->CreateShaderResourceView(t, nullptr, &v))) return 0;
    tw = w;
    th = h;
    return 1;
}

// ---- hd_hook.h ----
ID3D11Device* fe_d3d_device() { return dev; }
ID3D11DeviceContext* fe_d3d_context() { return ctx; }
void fe_set_hd_draw(HdDrawFn fn) { g_hd_draw = fn; }
bool fe_setting_enhanced() { return g_settings.enhanced != 0; }
int fe_setting_quality() { return g_settings.quality; }
int fe_setting_quality_scale() { return settings_quality_scale(g_settings.quality); }
int fe_setting_filter() { return g_settings.filter; }
int fe_setting_aspect() { return g_settings.aspect; }
bool fe_setting_hud_edges() { return g_settings.hud_edges != 0; }
bool fe_setting_wide_2d() { return g_settings.wide_2d != 0; }

ID3D11Device* d3d_dev(void) { return dev; }
ID3D11DeviceContext* d3d_ctx(void) { return ctx; }
D3DCompileFn d3d_compiler(void) { return g_compile; }

static int follow_resize() {
    RECT cr;
    GetClientRect(wnd, &cr);
    if (cr.right > 0 && cr.bottom > 0 && (cr.right != buf_w || cr.bottom != buf_h || g_need_resize)) {
        g_need_resize = 0;
        // ResizeBuffers fails while anything still refers to the old buffers, bound views included
        ctx->ClearState();
        rel(rtv); rel(back_tex);
        ctx->Flush();
        HRESULT hr = swap->ResizeBuffers(0, (UINT)cr.right, (UINT)cr.bottom, DXGI_FORMAT_UNKNOWN, 0);
        if (SUCCEEDED(hr) && make_rtv()) {
            buf_w = cr.right;
            buf_h = cr.bottom;
            fe_log("d3d11: swap chain resized to %dx%d", buf_w, buf_h);
            return 1;
        }
        fe_log("d3d11: resizing the swap chain to %ldx%ld failed (%08lX); making a new one", cr.right, cr.bottom,
               (unsigned long)hr);
        if (recreate_swapchain()) return 1;
        fe_log("d3d11: no swap chain; switching to GDI");
        release_all();
        return 0;
    }
    return 1;
}

static void save_backbuffer(const char* path);

// Draw a picture (whole texture) into the viewport through the filter / backdrop shader.
static void draw_picture(ID3D11ShaderResourceView* picture, bool linear, int px, int py, int pw, int ph) {
    if (!blit_cb) {
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = 32; bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        dev->CreateBuffer(&bd, nullptr, &blit_cb);
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (blit_cb && SUCCEEDED(ctx->Map(blit_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float* f = (float*)m.pData;
        // scanlines: one dark gap between each of the picture's lines (Evil Night: 240, not interlaced)
        f[0] = g_blit_dim; f[1] = g_blit_blur; f[2] = g_blit_scan; f[3] = (float)ARCADE_H;
        f[4] = g_texel_scale / (float)ARCADE_W; f[5] = g_texel_scale / (float)ARCADE_H;
        f[6] = (float)g_blit_crt; f[7] = 0;
        ctx->Unmap(blit_cb, 0);
    }
    D3D11_VIEWPORT vp = {(FLOAT)px, (FLOAT)py, (FLOAT)pw, (FLOAT)ph, 0, 1};
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(nullptr);
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(vs, nullptr, 0);
    ctx->PSSetShader(ps, nullptr, 0);
    ctx->PSSetShaderResources(0, 1, &picture);
    ID3D11SamplerState* smps[2] = {(linear || g_blit_smooth) ? samp_linear : samp, samp_linear};
    ctx->PSSetSamplers(0, 2, smps);
    ctx->PSSetConstantBuffers(0, 1, &blit_cb);
    if (g_nclip && clip_rs) {
        ctx->RSSetState(clip_rs);
        for (int i = 0; i < g_nclip; i++)
            if (g_clip[i].right > g_clip[i].left && g_clip[i].bottom > g_clip[i].top) { ctx->RSSetScissorRects(1, &g_clip[i]); ctx->Draw(3, 0); }
        ctx->RSSetState(nullptr);
    } else ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(0, 1, &none);
}

// The light-gun border: a white frame b pixels wide just outside the picture (px, py, pw, ph).
static void draw_gun_border(int px, int py, int pw, int ph, int b) {
    if (!white_srv) {
        static const uint32_t white = 0xFFFFFFFFu;
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = td.Height = 1; td.MipLevels = td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sd = {&white, 4, 4};
        if (FAILED(dev->CreateTexture2D(&td, &sd, &white_tex))) return;
        if (FAILED(dev->CreateShaderResourceView(white_tex, nullptr, &white_srv))) return;
    }
    const float dim = g_blit_dim, blur = g_blit_blur, scan = g_blit_scan;
    g_blit_dim = g_blit_blur = g_blit_scan = 0;          // pure white, whatever the screen filter
    const int x0 = px - b, y0 = py - b, x1 = px + pw + b;
    draw_picture(white_srv, false, x0, y0, x1 - x0, b);   // top
    draw_picture(white_srv, false, x0, py + ph, x1 - x0, b);   // bottom
    draw_picture(white_srv, false, x0, py, b, ph);        // left
    draw_picture(white_srv, false, px + pw, py, b, ph);   // right
    g_blit_dim = dim; g_blit_blur = blur; g_blit_scan = scan;
}

// Picture > Sides: what fills the screen beside a 4:3 picture (px, py, pw, ph). Blurred picture (as ReFury's widescreen
// sides): the picture stretched over the whole screen, darkened and blurred; Bezel art: bezel.png stretched over the
// screen (after jackiebrown098's patch, GitHub issue 4). Either is drawn only beside the picture, never over it, so
// aiming is untouched.
static void draw_sides(ID3D11ShaderResourceView* picture, int px, int py, int pw, int ph) {
    const int mode = g_settings.sides;
    if (!mode || pw <= 0 || ph <= 0 || (px <= 0 && py <= 0 && px + pw >= buf_w && py + ph >= buf_h)) return;
    if (mode == 2) {
        if (!bezel_tried) { bezel_tried = 1; bezel_srv = ui_d3d_load_bezel(); }
        picture = bezel_srv;
    }
    if (!picture) return;
    if (mode == 1) {
        // shrink the picture to 32 x 28 (each pixel the average of its part), then blur that over the sides: smooth
        // light and colour from the screen rather than a pattern
        if (!sides_tex) {
            D3D11_TEXTURE2D_DESC td = {};
            td.Width = 32; td.Height = 28; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &sides_tex)) || FAILED(dev->CreateRenderTargetView(sides_tex, nullptr, &sides_rtv)) ||
                FAILED(dev->CreateShaderResourceView(sides_tex, nullptr, &sides_srv))) { rel(sides_srv); rel(sides_rtv); rel(sides_tex); return; }
        }
        const float dim = g_blit_dim, blur = g_blit_blur, scan = g_blit_scan;
        const int crt = g_blit_crt;
        ID3D11RenderTargetView* keep_rtv = rtv;
        rtv = sides_rtv;
        g_blit_dim = 0; g_blit_blur = 1; g_blit_scan = 0; g_blit_crt = 0; g_texel_scale = 4.0f;   // (taps 10 pixels apart)
        draw_picture(picture, true, 0, 0, 32, 28);
        rtv = keep_rtv; g_texel_scale = 1.0f;
        g_blit_dim = dim; g_blit_blur = blur; g_blit_scan = scan; g_blit_crt = crt;
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        picture = sides_srv;
    }
    if (!clip_rs) {
        D3D11_RASTERIZER_DESC rd = {};
        rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE; rd.ScissorEnable = TRUE;
        if (FAILED(dev->CreateRasterizerState(&rd, &clip_rs))) return;
    }
    const D3D11_RECT clip[4] = {{0, 0, px, buf_h}, {px + pw, 0, buf_w, buf_h}, {px, 0, px + pw, py}, {px, py + ph, px + pw, buf_h}};
    const float dim = g_blit_dim, blur = g_blit_blur, scan = g_blit_scan;
    const int crt = g_blit_crt;
    g_blit_dim = mode == 1 ? 0.7f : 0; g_blit_blur = mode == 1 ? 1.0f : 0; g_blit_scan = 0; g_blit_crt = 0;
    g_texel_scale = mode == 1 ? 6.4f : 1.0f;        // (the shrunk picture: one of its pixels per tap)
    g_clip = clip; g_nclip = 4;
    draw_picture(picture, true, 0, 0, buf_w, buf_h);
    g_nclip = 0; g_clip = nullptr; g_texel_scale = 1.0f;
    g_blit_dim = dim; g_blit_blur = blur; g_blit_scan = scan; g_blit_crt = crt;
}

// Save states (fe_slots.cpp): the picture of the frame being saved, before the menu or a screen filter goes on it.
static void grab_picture(bool hd, const uint32_t* rgb, int w, int h, int px, int py, int pw, int ph) {
    const float aspect = ph > 0 ? (float)pw / (float)ph : 4.0f / 3.0f;
    if (!hd) { slots_take_picture((const uint8_t*)rgb, w * 4, w, h, aspect); return; }
    D3D11_TEXTURE2D_DESC td;
    back_tex->GetDesc(&td);
    if (pw <= 0 || ph <= 0 || px < 0 || py < 0 || (UINT)(px + pw) > td.Width || (UINT)(py + ph) > td.Height) { slots_take_picture(nullptr, 0, 0, 0, 1); return; }
    td.Width = (UINT)pw; td.Height = (UINT)ph;
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
    ID3D11Texture2D* st = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &st))) { slots_take_picture(nullptr, 0, 0, 0, 1); return; }
    D3D11_BOX box = {(UINT)px, (UINT)py, 0, (UINT)(px + pw), (UINT)(py + ph), 1};
    ctx->CopySubresourceRegion(st, 0, 0, 0, 0, back_tex, 0, &box);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
        slots_take_picture((const uint8_t*)m.pData, (int)m.RowPitch, pw, ph, aspect);
        ctx->Unmap(st, 0);
    } else slots_take_picture(nullptr, 0, 0, 0, 1);
    st->Release();
}

// The filter preview card (menu, Picture > Screen filter): the paused game close up, through the screen filter
// as it is set, without the menu's darkening. Close up so the filter can be seen at the card's size: the
// card shows the middle of the picture at 1.6 screen pixels per arcade line (at 1080 lines; more on bigger
// screens), so scanlines, the CRT's beams and its stripes look as they do full screen. (From ReFury 0.1.10.)
static void draw_preview(ID3D11ShaderResourceView* picture, bool linear, int pw, int ph) {
    int cw, ch;
    ui_d3d_preview_size(&cw, &ch);
    if (cw <= 8 || ch <= 8 || pw <= 0 || ph <= 0) return;
    if (cw != prev_w || ch != prev_h || !prev_tex) {
        rel(prev_srv); rel(prev_rtv); rel(prev_tex); prev_w = prev_h = 0;
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = (UINT)cw; td.Height = (UINT)ch; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &prev_tex)) || FAILED(dev->CreateRenderTargetView(prev_tex, nullptr, &prev_rtv)) ||
            FAILED(dev->CreateShaderResourceView(prev_tex, nullptr, &prev_srv))) { rel(prev_srv); rel(prev_rtv); rel(prev_tex); return; }
        prev_w = cw; prev_h = ch;
    }
    const float scale = (float)buf_h / 1080.0f;
    const int fh = (int)(1.6f * 448 * (scale > 1 ? scale : 1) + 0.5f), fw = (int)((float)fh * (float)pw / (float)ph + 0.5f);
    const int fx = cw / 2 - fw / 2, fy = ch / 2 - (int)(fh * 0.55f);     // (a little below the middle)
    const float keep_dim = g_blit_dim, keep_blur = g_blit_blur;
    ID3D11RenderTargetView* keep_rtv = rtv;
    g_blit_dim = g_blit_blur = 0;
    rtv = prev_rtv;
    static const FLOAT black[4] = {0, 0, 0, 1};
    ctx->ClearRenderTargetView(prev_rtv, black);
    draw_picture(picture, linear, fx, fy, fw, fh);
    rtv = keep_rtv;
    g_blit_dim = keep_dim; g_blit_blur = keep_blur;
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
}

int d3d_present(const uint32_t* rgb, int w, int h) {
    if (!swap || !follow_resize()) return 0;
    int px, py, pw, ph;
    picture_rect(buf_w, buf_h, &px, &py, &pw, &ph);
    static const FLOAT black[4] = {0, 0, 0, 1};
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->ClearRenderTargetView(rtv, black);

    // the high-resolution renderer, if one is plugged in and wanted
    bool hd = false;
    // (also, with Original graphics, for a frame whose picture was made without the 3D: see video.cpp)
    if (g_hd_draw && (g_settings.enhanced || !video_picture_has_3d()) && pw > 0 && ph > 0) {
        int hx = px, hy = py, hw = pw, hh = ph;
        if (g_aspect_mode == ASPECT_WIDE) picture_rect_wide(buf_w, buf_h, &hx, &hy, &hw, &hh);
        hd = g_hd_draw(rtv, hx, hy, hw, hh);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        if (hd) { px = hx; py = hy; pw = hw; ph = hh; }     // the filters below cover what was drawn
    }
    if (slots_picture_wanted()) grab_picture(hd, rgb, w, h, px, py, pw, ph);
    if (!hd) {
        if (!ensure_texture(tex, srv, tex_w, tex_h, w, h, true)) return 0;
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ctx->Map(tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return 0;
        for (int y = 0; y < h; y++) memcpy((uint8_t*)m.pData + (size_t)y * m.RowPitch, rgb + (size_t)y * w, (size_t)w * 4);
        ctx->Unmap(tex, 0);
        draw_preview(srv, false, pw, ph);
        draw_picture(srv, false, px, py, pw, ph);
    } else if (g_blit_dim > 0 || g_blit_blur > 0 || g_blit_scan > 0 || g_blit_crt) {
        // filters on top of the high-resolution picture: copy its area out and draw it back through the shader
        if (ensure_texture(scratch, scratch_srv, scratch_w, scratch_h, pw, ph, false)) {
            D3D11_BOX box = {(UINT)px, (UINT)py, 0, (UINT)(px + pw), (UINT)(py + ph), 1};
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->CopySubresourceRegion(scratch, 0, 0, 0, 0, back_tex, 0, &box);
            draw_preview(scratch_srv, true, pw, ph);
            draw_picture(scratch_srv, true, px, py, pw, ph);
        }
    }
    if (g_settings.sides && g_aspect_mode != ASPECT_STRETCH) {     // Picture > Sides
        ID3D11ShaderResourceView* pic = srv;
        if (hd && g_settings.sides == 1) {      // (the high-resolution picture: copied out to blur it)
            pic = nullptr;
            if (ensure_texture(scratch, scratch_srv, scratch_w, scratch_h, pw, ph, false)) {
                D3D11_BOX box = {(UINT)px, (UINT)py, 0, (UINT)(px + pw), (UINT)(py + ph), 1};
                ctx->OMSetRenderTargets(0, nullptr, nullptr);
                ctx->CopySubresourceRegion(scratch, 0, 0, 0, 0, back_tex, 0, &box);
                pic = scratch_srv;
            }
        }
        draw_sides(pic, px, py, pw, ph);
    }
    if (const int b = gun_border_px(buf_h)) draw_gun_border(px, py, pw, ph, b);
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ui_d3d_render(buf_w, buf_h);                    // menu, toasts, frame-rate counter
    if (g_save_backbuffer) { save_backbuffer(g_save_backbuffer); g_save_backbuffer = nullptr; }
    HRESULT hr = swap->Present(sync_interval, 0);
    if (FAILED(hr) && hr != DXGI_ERROR_DEVICE_REMOVED && hr != DXGI_ERROR_DEVICE_RESET) {
        // the swap chain is in a bad state (e.g. after a full-screen change): make a new one and carry on
        static int retries;
        if (retries < 20 && recreate_swapchain()) {
            retries++;
            fe_log("d3d11: present failed (%08lX); made a new swap chain", (unsigned long)hr);
            return 1;
        }
    }
    if (FAILED(hr)) {
        fe_log("d3d11: present failed (%08lX)", (unsigned long)hr);
        release_all();
        return 0;
    }
    return 1;
}

// Save the back buffer (what is about to be shown) as a 24-bit BMP.
static void save_backbuffer(const char* path) {
    ID3D11Texture2D* st = nullptr;
    D3D11_TEXTURE2D_DESC td;
    back_tex->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &st))) return;
    ctx->CopyResource(st, back_tex);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
        FILE* f = fopen(path, "wb");
        if (f) {
            int w = (int)td.Width, h = (int)td.Height, row = (w * 3 + 3) & ~3;
            uint32_t data = (uint32_t)(row * h), file = 54 + data;
            uint8_t hdr[54] = {'B', 'M'};
            memcpy(hdr + 2, &file, 4); hdr[10] = 54; hdr[14] = 40;
            memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4); hdr[26] = 1; hdr[28] = 24; memcpy(hdr + 34, &data, 4);
            fwrite(hdr, 1, 54, f);
            uint8_t* line = (uint8_t*)calloc(1, (size_t)row);
            for (int y = h - 1; y >= 0; y--) {
                const uint8_t* src = (const uint8_t*)m.pData + (size_t)y * m.RowPitch;
                for (int x = 0; x < w; x++) { line[x * 3] = src[x * 4]; line[x * 3 + 1] = src[x * 4 + 1]; line[x * 3 + 2] = src[x * 4 + 2]; }
                fwrite(line, 1, (size_t)row, f);
            }
            free(line);
            fclose(f);
            fe_log("saved screen to %s", path);
        }
        ctx->Unmap(st, 0);
    }
    st->Release();
}
