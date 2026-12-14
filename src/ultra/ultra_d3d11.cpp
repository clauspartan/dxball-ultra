#include "ultra_d3d11.h"
#include "ultra_engine.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <dxgi1_5.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

struct UltraGpuTex {
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
    int width;
    int height;
    uint32_t version;
};

struct UltraVertex {
    float x, y;
    float u, v;
    float r, g, b, a;
    float mode;      /* 0 = palettized texture, 1 = palettized keyed, 2 = solid pal index (r), 3 = direct RGBA */
    float key_index; /* normalized color key index (0..1) */
};

static ID3D11Device *g_dev = nullptr;
static ID3D11DeviceContext *g_ctx = nullptr;
static IDXGISwapChain1 *g_swap = nullptr;
static ID3D11RenderTargetView *g_rtv = nullptr;
static ID3D11VertexShader *g_vs = nullptr;
static ID3D11PixelShader *g_ps = nullptr;
static ID3D11InputLayout *g_layout = nullptr;
static ID3D11Buffer *g_vb = nullptr;
static ID3D11SamplerState *g_samp_point = nullptr;
static ID3D11SamplerState *g_samp_linear = nullptr;
static ID3D11BlendState *g_blend = nullptr;
static ID3D11RasterizerState *g_rast = nullptr;
static ID3D11Texture2D *g_pal_tex = nullptr;
static ID3D11ShaderResourceView *g_pal_srv = nullptr;
static ID3D11Texture2D *g_dummy_tex = nullptr;
static ID3D11ShaderResourceView *g_dummy_srv = nullptr;

static int g_pal_dirty = 1;
static int g_allow_tearing = 0;
static int g_backbuf_w = 0;
static int g_backbuf_h = 0;

static constexpr size_t MAX_BATCH_VERTS = 65536;
static std::vector<UltraVertex> g_batch;
static ID3D11ShaderResourceView *g_current_srv = nullptr;
static int g_current_linear = 0;

static const char *g_shader_hlsl = R"(
struct VSIn {
    float2 pos   : POSITION;
    float2 uv    : TEXCOORD0;
    float4 color : COLOR0;
    float2 extra : TEXCOORD1;
};

struct PSIn {
    float4 pos   : SV_POSITION;
    float2 uv    : TEXCOORD0;
    float4 color : COLOR0;
    float2 extra : TEXCOORD1;
};

Texture2D<float>  g_index_tex : register(t0);
Texture2D<float4> g_pal_tex   : register(t1);
SamplerState      g_samp_tex  : register(s0);
SamplerState      g_samp_pal  : register(s1);

PSIn VSMain(VSIn input) {
    PSIn o;
    float ndc_x = (input.pos.x / 640.0) * 2.0 - 1.0;
    float ndc_y = 1.0 - (input.pos.y / 480.0) * 2.0;
    o.pos = float4(ndc_x, ndc_y, 0.0, 1.0);
    o.uv = input.uv;
    o.color = input.color;
    o.extra = input.extra;
    return o;
}

float4 PSMain(PSIn input) : SV_TARGET {
    float mode = input.extra.x;
    if (mode > 2.5) {
        return input.color;
    }
    if (mode > 1.5) {
        float idx = input.color.r;
        float4 c = g_pal_tex.SampleLevel(g_samp_pal, float2((idx * 255.0 + 0.5) / 256.0, 0.5), 0);
        return float4(c.rgb, 1.0);
    }
    float raw = g_index_tex.Sample(g_samp_tex, input.uv);
    float idx_int = floor(raw * 255.0 + 0.5);
    if (mode > 0.5) {
        float key_int = floor(input.extra.y * 255.0 + 0.5);
        if (abs(idx_int - key_int) < 0.5) {
            discard;
        }
    }
    float4 rgb = g_pal_tex.SampleLevel(g_samp_pal, float2((idx_int + 0.5) / 256.0, 0.5), 0);
    return float4(rgb.rgb, 1.0);
}
)";

typedef HRESULT (WINAPI *PFN_D3DCompile)(
    LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *,
    LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);

static PFN_D3DCompile load_d3dcompile(void)
{
    static PFN_D3DCompile fn = nullptr;
    if (fn != nullptr) return fn;
    const char *dlls[] = { "d3dcompiler_47.dll", "d3dcompiler_46.dll", "d3dcompiler_43.dll" };
    for (int i = 0; i < 3; ++i) {
        HMODULE mod = LoadLibraryA(dlls[i]);
        if (mod != nullptr) {
            fn = reinterpret_cast<PFN_D3DCompile>(GetProcAddress(mod, "D3DCompile"));
            if (fn != nullptr) return fn;
        }
    }
    return nullptr;
}

static void update_viewport_metrics(int w, int h)
{
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    ultra_client_w = w;
    ultra_client_h = h;

    /* Preserve exact 4:3 aspect ratio centered with black pillarbox/letterbox.
       When ultra_linear_filter == 1 (F8), snap to largest exact integer multiple of 640x480! */
    int vw, vh;
    if (ultra_linear_filter && w >= 640 && h >= 480) {
        int scale = std::min(w / 640, h / 480);
        if (scale < 1) scale = 1;
        vw = 640 * scale;
        vh = 480 * scale;
    } else {
        double target_aspect = 4.0 / 3.0;
        double win_aspect = (double)w / (double)h;
        if (win_aspect >= target_aspect) {
            vh = h;
            vw = (int)std::lround((double)h * target_aspect);
            if (vw > w) vw = w;
        } else {
            vw = w;
            vh = (int)std::lround((double)w / target_aspect);
            if (vh > h) vh = h;
        }
    }
    ultra_viewport_w = vw;
    ultra_viewport_h = vh;
    ultra_viewport_x = (w - vw) / 2;
    ultra_viewport_y = (h - vh) / 2;
}

static void create_rtv(void)
{
    if (g_rtv != nullptr) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
    ID3D11Texture2D *back = nullptr;
    if (SUCCEEDED(g_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&back)))) {
        g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
        D3D11_TEXTURE2D_DESC d;
        back->GetDesc(&d);
        g_backbuf_w = (int)d.Width;
        g_backbuf_h = (int)d.Height;
        back->Release();
        update_viewport_metrics(g_backbuf_w, g_backbuf_h);
    }
}

static void flush_batch(void)
{
    if (g_batch.empty() || g_ctx == nullptr || g_vb == nullptr) return;

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(g_ctx->Map(g_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        size_t count = std::min(g_batch.size(), MAX_BATCH_VERTS);
        std::memcpy(mapped.pData, g_batch.data(), count * sizeof(UltraVertex));
        g_ctx->Unmap(g_vb, 0);

        UINT stride = sizeof(UltraVertex);
        UINT offset = 0;
        g_ctx->IASetVertexBuffers(0, 1, &g_vb, &stride, &offset);
        g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        ID3D11ShaderResourceView *srvs[2] = {
            g_current_srv ? g_current_srv : g_dummy_srv,
            g_pal_srv
        };
        g_ctx->PSSetShaderResources(0, 2, srvs);

        ID3D11SamplerState *samps[2] = {
            g_current_linear ? g_samp_linear : g_samp_point,
            g_samp_point
        };
        g_ctx->PSSetSamplers(0, 2, samps);

        g_ctx->Draw((UINT)count, 0);
    }
    g_batch.clear();
}

static void push_quad(ID3D11ShaderResourceView *srv, int linear,
                      float x0, float y0, float x1, float y1,
                      float u0, float v0, float u1, float v1,
                      float r, float g, float b, float a,
                      float mode, float key_norm)
{
    if (srv != g_current_srv || linear != g_current_linear || g_batch.size() + 6 > MAX_BATCH_VERTS) {
        flush_batch();
        g_current_srv = srv;
        g_current_linear = linear;
    }

    UltraVertex v00 = { x0, y0, u0, v0, r, g, b, a, mode, key_norm };
    UltraVertex v10 = { x1, y0, u1, v0, r, g, b, a, mode, key_norm };
    UltraVertex v01 = { x0, y1, u0, v1, r, g, b, a, mode, key_norm };
    UltraVertex v11 = { x1, y1, u1, v1, r, g, b, a, mode, key_norm };

    g_batch.push_back(v00);
    g_batch.push_back(v10);
    g_batch.push_back(v01);
    g_batch.push_back(v10);
    g_batch.push_back(v11);
    g_batch.push_back(v01);
}

static ID3D11ShaderResourceView *ensure_surface_gpu(UltraSurface *surf)
{
    if (surf == nullptr || g_dev == nullptr || g_ctx == nullptr) return nullptr;
    UltraGpuTex *gpu = reinterpret_cast<UltraGpuTex *>(surf->gpu_handle);
    if (gpu != nullptr && (gpu->width != surf->width || gpu->height != surf->height)) {
        ultra_d3d11_release_surface_gpu(gpu);
        surf->gpu_handle = nullptr;
        gpu = nullptr;
    }

    if (gpu == nullptr) {
        gpu = new UltraGpuTex();
        std::memset(gpu, 0, sizeof(UltraGpuTex));
        gpu->width = surf->width;
        gpu->height = surf->height;
        gpu->version = 0;

        D3D11_TEXTURE2D_DESC td;
        std::memset(&td, 0, sizeof(td));
        td.Width = (UINT)surf->width;
        td.Height = (UINT)surf->height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

        if (FAILED(g_dev->CreateTexture2D(&td, nullptr, &gpu->tex))) {
            delete gpu;
            return nullptr;
        }
        if (FAILED(g_dev->CreateShaderResourceView(gpu->tex, nullptr, &gpu->srv))) {
            gpu->tex->Release();
            delete gpu;
            return nullptr;
        }
        surf->gpu_handle = gpu;
    }

    if (gpu->version != surf->version) {
        D3D11_MAPPED_SUBRESOURCE mapped;
        if (SUCCEEDED(g_ctx->Map(gpu->tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            uint8_t *dst = reinterpret_cast<uint8_t *>(mapped.pData);
            const uint8_t *src = surf->pixels.data();
            for (int y = 0; y < surf->height; ++y) {
                std::memcpy(dst + (size_t)y * (size_t)mapped.RowPitch,
                            src + (size_t)y * (size_t)surf->pitch,
                            (size_t)surf->width);
            }
            g_ctx->Unmap(gpu->tex, 0);
            gpu->version = surf->version;
        }
    }
    return gpu->srv;
}

static void upload_palette_if_dirty(void)
{
    if (!g_pal_dirty || g_pal_tex == nullptr || g_ctx == nullptr) return;
    const DxBallPaletteEntry *pal = ultra_ddraw_get_palette();
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(g_ctx->Map(g_pal_tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        uint8_t *dst = reinterpret_cast<uint8_t *>(mapped.pData);
        for (int i = 0; i < 256; ++i) {
            dst[i * 4 + 0] = pal[i].red;
            dst[i * 4 + 1] = pal[i].green;
            dst[i * 4 + 2] = pal[i].blue;
            dst[i * 4 + 3] = 255;
        }
        g_ctx->Unmap(g_pal_tex, 0);
        g_pal_dirty = 0;
    }
}

extern "C" void ultra_d3d11_release_surface_gpu(void *gpu_handle)
{
    if (gpu_handle == nullptr) return;
    UltraGpuTex *gpu = reinterpret_cast<UltraGpuTex *>(gpu_handle);
    if (gpu->srv) gpu->srv->Release();
    if (gpu->tex) gpu->tex->Release();
    delete gpu;
}

extern "C" void ultra_d3d11_notify_palette_dirty(void)
{
    g_pal_dirty = 1;
}

extern "C" int ultra_d3d11_init(HWND hwnd)
{
    if (g_dev != nullptr) return 1;

    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = std::max(1, (int)(rc.right - rc.left));
    int h = std::max(1, (int)(rc.bottom - rc.top));

    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL chosen = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                   levels, 3, D3D11_SDK_VERSION, &g_dev, &chosen, &g_ctx);
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                               levels, 3, D3D11_SDK_VERSION, &g_dev, &chosen, &g_ctx);
        if (FAILED(hr)) return 0;
    }

    IDXGIDevice1 *dxgi_dev = nullptr;
    IDXGIAdapter *adapter = nullptr;
    IDXGIFactory2 *factory2 = nullptr;
    hr = g_dev->QueryInterface(__uuidof(IDXGIDevice1), reinterpret_cast<void **>(&dxgi_dev));
    if (FAILED(hr)) return 0;

    /* Minimize input-to-photon latency for 240Hz paddle response */
    dxgi_dev->SetMaximumFrameLatency(1);
    dxgi_dev->GetAdapter(&adapter);
    adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void **>(&factory2));

    IDXGIFactory5 *factory5 = nullptr;
    if (SUCCEEDED(factory2->QueryInterface(__uuidof(IDXGIFactory5), reinterpret_cast<void **>(&factory5)))) {
        BOOL tearing = FALSE;
        if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing)))) {
            g_allow_tearing = tearing ? 1 : 0;
        }
        factory5->Release();
    }

    DXGI_SWAP_CHAIN_DESC1 scd;
    std::memset(&scd, 0, sizeof(scd));
    scd.Width = (UINT)w;
    scd.Height = (UINT)h;
    scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2;
    scd.Scaling = DXGI_SCALING_STRETCH;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    scd.Flags = g_allow_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

    hr = factory2->CreateSwapChainForHwnd(g_dev, hwnd, &scd, nullptr, nullptr, &g_swap);
    if (FAILED(hr)) {
        /* Fallback for older systems without FLIP_DISCARD */
        scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        scd.Flags = 0;
        g_allow_tearing = 0;
        hr = factory2->CreateSwapChainForHwnd(g_dev, hwnd, &scd, nullptr, nullptr, &g_swap);
    }

    /* Disable DXGI's default Alt+Enter exclusive mode so our borderless fullscreen handles Alt+Enter cleanly */
    factory2->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

    factory2->Release();
    adapter->Release();
    dxgi_dev->Release();
    if (FAILED(hr)) return 0;

    create_rtv();

    /* Compile embedded shaders */
    PFN_D3DCompile compile_fn = load_d3dcompile();
    if (compile_fn == nullptr) return 0;

    ID3DBlob *vs_blob = nullptr;
    ID3DBlob *ps_blob = nullptr;
    ID3DBlob *err_blob = nullptr;

    hr = compile_fn(g_shader_hlsl, std::strlen(g_shader_hlsl), "ultra.hlsl", nullptr, nullptr,
                    "VSMain", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs_blob, &err_blob);
    if (err_blob) { err_blob->Release(); err_blob = nullptr; }
    if (FAILED(hr)) return 0;

    hr = compile_fn(g_shader_hlsl, std::strlen(g_shader_hlsl), "ultra.hlsl", nullptr, nullptr,
                    "PSMain", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps_blob, &err_blob);
    if (err_blob) { err_blob->Release(); err_blob = nullptr; }
    if (FAILED(hr)) { vs_blob->Release(); return 0; }

    g_dev->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &g_vs);
    g_dev->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &g_ps);

    D3D11_INPUT_ELEMENT_DESC elems[4] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 8,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,       0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    g_dev->CreateInputLayout(elems, 4, vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), &g_layout);
    vs_blob->Release();
    ps_blob->Release();

    /* Dynamic vertex buffer */
    D3D11_BUFFER_DESC vbd;
    std::memset(&vbd, 0, sizeof(vbd));
    vbd.ByteWidth = (UINT)(MAX_BATCH_VERTS * sizeof(UltraVertex));
    vbd.Usage = D3D11_USAGE_DYNAMIC;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    vbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    g_dev->CreateBuffer(&vbd, nullptr, &g_vb);

    /* Point & Linear samplers */
    D3D11_SAMPLER_DESC sd;
    std::memset(&sd, 0, sizeof(sd));
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    g_dev->CreateSamplerState(&sd, &g_samp_point);

    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    g_dev->CreateSamplerState(&sd, &g_samp_linear);

    /* Alpha blend state (used for HUD pill) */
    D3D11_BLEND_DESC bd;
    std::memset(&bd, 0, sizeof(bd));
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    g_dev->CreateBlendState(&bd, &g_blend);

    /* Rasterizer state (no culling) */
    D3D11_RASTERIZER_DESC rd;
    std::memset(&rd, 0, sizeof(rd));
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    g_dev->CreateRasterizerState(&rd, &g_rast);

    /* 256x1 Palette texture */
    D3D11_TEXTURE2D_DESC ptd;
    std::memset(&ptd, 0, sizeof(ptd));
    ptd.Width = 256;
    ptd.Height = 1;
    ptd.MipLevels = 1;
    ptd.ArraySize = 1;
    ptd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    ptd.SampleDesc.Count = 1;
    ptd.Usage = D3D11_USAGE_DYNAMIC;
    ptd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ptd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    g_dev->CreateTexture2D(&ptd, nullptr, &g_pal_tex);
    g_dev->CreateShaderResourceView(g_pal_tex, nullptr, &g_pal_srv);

    /* 1x1 dummy R8 texture */
    D3D11_TEXTURE2D_DESC dtd;
    std::memset(&dtd, 0, sizeof(dtd));
    dtd.Width = 1;
    dtd.Height = 1;
    dtd.MipLevels = 1;
    dtd.ArraySize = 1;
    dtd.Format = DXGI_FORMAT_R8_UNORM;
    dtd.SampleDesc.Count = 1;
    dtd.Usage = D3D11_USAGE_IMMUTABLE;
    dtd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    uint8_t zero = 0;
    D3D11_SUBRESOURCE_DATA init_data = { &zero, 1, 0 };
    g_dev->CreateTexture2D(&dtd, &init_data, &g_dummy_tex);
    g_dev->CreateShaderResourceView(g_dummy_tex, nullptr, &g_dummy_srv);

    g_pal_dirty = 1;
    g_batch.reserve(2048);
    return 1;
}

extern "C" void ultra_d3d11_resize(int width, int height)
{
    if (g_swap == nullptr || width < 1 || height < 1) return;
    if (width == g_backbuf_w && height == g_backbuf_h) {
        update_viewport_metrics(width, height);
        return;
    }

    g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
    if (g_rtv != nullptr) {
        g_rtv->Release();
        g_rtv = nullptr;
    }

    UINT flags = g_allow_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    if (SUCCEEDED(g_swap->ResizeBuffers(0, (UINT)width, (UINT)height, DXGI_FORMAT_UNKNOWN, flags))) {
        create_rtv();
    }
}

extern "C" void ultra_d3d11_shutdown(void)
{
    if (g_dummy_srv) { g_dummy_srv->Release(); g_dummy_srv = nullptr; }
    if (g_dummy_tex) { g_dummy_tex->Release(); g_dummy_tex = nullptr; }
    if (g_pal_srv) { g_pal_srv->Release(); g_pal_srv = nullptr; }
    if (g_pal_tex) { g_pal_tex->Release(); g_pal_tex = nullptr; }
    if (g_rast) { g_rast->Release(); g_rast = nullptr; }
    if (g_blend) { g_blend->Release(); g_blend = nullptr; }
    if (g_samp_linear) { g_samp_linear->Release(); g_samp_linear = nullptr; }
    if (g_samp_point) { g_samp_point->Release(); g_samp_point = nullptr; }
    if (g_vb) { g_vb->Release(); g_vb = nullptr; }
    if (g_layout) { g_layout->Release(); g_layout = nullptr; }
    if (g_ps) { g_ps->Release(); g_ps = nullptr; }
    if (g_vs) { g_vs->Release(); g_vs = nullptr; }
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
    if (g_swap) { g_swap->Release(); g_swap = nullptr; }
    if (g_ctx) { g_ctx->Release(); g_ctx = nullptr; }
    if (g_dev) { g_dev->Release(); g_dev = nullptr; }
}

extern "C" void ultra_d3d11_begin_frame(void)
{
    if (g_ctx == nullptr || g_rtv == nullptr) return;
    upload_palette_if_dirty();

    float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    g_ctx->ClearRenderTargetView(g_rtv, black);
    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);

    D3D11_VIEWPORT vp;
    vp.TopLeftX = (FLOAT)ultra_viewport_x;
    vp.TopLeftY = (FLOAT)ultra_viewport_y;
    vp.Width = (FLOAT)ultra_viewport_w;
    vp.Height = (FLOAT)ultra_viewport_h;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->RSSetState(g_rast);

    float blend_factor[4] = { 0, 0, 0, 0 };
    g_ctx->OMSetBlendState(g_blend, blend_factor, 0xFFFFFFFFu);

    g_ctx->IASetInputLayout(g_layout);
    g_ctx->VSSetShader(g_vs, nullptr, 0);
    g_ctx->PSSetShader(g_ps, nullptr, 0);

    g_batch.clear();
    g_current_srv = nullptr;
    g_current_linear = 0;
}

extern "C" void ultra_d3d11_draw_surface(UltraSurface *surf,
                                         float dx, float dy, float dw, float dh,
                                         float sl, float st, float sr, float sb,
                                         int color_key)
{
    if (surf == nullptr || dw <= 0.0f || dh <= 0.0f) return;
    ID3D11ShaderResourceView *srv = ensure_surface_gpu(surf);
    if (srv == nullptr) return;

    float inv_w = 1.0f / (float)surf->width;
    float inv_h = 1.0f / (float)surf->height;
    float u0 = sl * inv_w;
    float v0 = st * inv_h;
    float u1 = sr * inv_w;
    float v1 = sb * inv_h;

    /* For palettized indexed textures, ALWAYS use point sampling so palette indices don't blend! */
    int use_linear = 0;
    float mode = color_key ? 1.0f : 0.0f;
    float key_norm = (float)surf->color_key_low / 255.0f;
    push_quad(srv, use_linear, dx, dy, dx + dw, dy + dh, u0, v0, u1, v1,
              1.0f, 1.0f, 1.0f, 1.0f, mode, key_norm);
}

extern "C" void ultra_d3d11_draw_pal_rect(float dx, float dy, float dw, float dh, uint8_t pal_index)
{
    float idx_norm = (float)pal_index / 255.0f;
    push_quad(g_dummy_srv, 0, dx, dy, dx + dw, dy + dh, 0.0f, 0.0f, 1.0f, 1.0f,
              idx_norm, 0.0f, 0.0f, 1.0f, 2.0f, 0.0f);
}

/* Compact 3x5 bitmap font for the optional F11 FPS/Hz/VSync HUD */
static uint16_t tiny_glyph(char c)
{
    switch (c) {
    case '0': return 0x7B6F; case '1': return 0x2492; case '2': return 0x73E7;
    case '3': return 0x73CF; case '4': return 0x5BC9; case '5': return 0x79CF;
    case '6': return 0x79EF; case '7': return 0x7249; case '8': return 0x7BEF;
    case '9': return 0x7BCF; case 'A': return 0x2BED; case 'B': return 0x6BEF;
    case 'C': return 0x7247; case 'D': return 0x6B6E; case 'E': return 0x79E7;
    case 'F': return 0x79E4; case 'G': return 0x72EF; case 'H': return 0x5BED;
    case 'I': return 0x7497; case 'L': return 0x4927; case 'M': return 0x5FED;
    case 'N': return 0x7B6D; case 'O': return 0x7B6F; case 'P': return 0x7BE4;
    case 'R': return 0x6BED; case 'S': return 0x79CF; case 'T': return 0x7492;
    case 'U': return 0x5B6F; case 'V': return 0x5B6A; case 'W': return 0x5BFA;
    case 'X': return 0x5AAD; case 'Y': return 0x5AAA; case 'Z': return 0x72A7;
    case '.': return 0x0002; case '|': return 0x2492; case ':': return 0x0410;
    case '-': return 0x01C0; case ' ': return 0x0000;
    default:  return 0x0000;
    }
}

static void draw_tiny_text(float x, float y, float scale, const char *text,
                           float r, float g, float b, float a)
{
    float cx = x;
    for (const char *p = text; *p; ++p) {
        char ch = *p;
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        uint16_t bits = tiny_glyph(ch);
        for (int row = 0; row < 5; ++row) {
            for (int col = 0; col < 3; ++col) {
                int bit = 14 - (row * 3 + col);
                if ((bits >> bit) & 1) {
                    push_quad(g_dummy_srv, 0,
                              cx + col * scale, y + row * scale,
                              cx + (col + 1) * scale, y + (row + 1) * scale,
                              0, 0, 1, 1, r, g, b, a, 3.0f, 0.0f);
                }
            }
        }
        cx += 4.0f * scale;
    }
}

extern "C" void ultra_d3d11_draw_hud(void)
{
    if (!ultra_show_hud) return;

    char buf[96];
    std::snprintf(buf, sizeof(buf), "%3.0f FPS  %4.1fMS  %s  VSYNC:%s",
                  ultra_measured_fps,
                  ultra_measured_frame_ms,
                  ultra_smooth_240hz ? "ULTRA" : "60HZ ",
                  ultra_vsync_enabled ? "ON" : "OFF");

    float scale = 1.0f;
    float text_w = (float)std::strlen(buf) * 4.0f * scale;
    float pad_x = 5.0f;
    float pad_y = 3.0f;
    float box_w = text_w + pad_x * 2.0f;
    float box_h = 5.0f * scale + pad_y * 2.0f;
    float bx = (640.0f - box_w) * 0.5f;
    float by = 2.0f;

    /* Subtle dark pill at top center (completely clear of score & lives) */
    push_quad(g_dummy_srv, 0, bx, by, bx + box_w, by + box_h,
              0, 0, 1, 1, 0.04f, 0.06f, 0.10f, 0.72f, 3.0f, 0.0f);
    draw_tiny_text(bx + pad_x, by + pad_y, scale, buf,
                   ultra_smooth_240hz ? 0.35f : 0.95f,
                   ultra_smooth_240hz ? 0.95f : 0.75f,
                   ultra_smooth_240hz ? 0.65f : 0.35f,
                   0.95f);
}

extern "C" void ultra_d3d11_end_frame_and_present(void)
{
    if (g_swap == nullptr) return;
    flush_batch();

    if (ultra_vsync_enabled) {
        g_swap->Present(1, 0);
    } else {
        UINT flags = g_allow_tearing ? DXGI_PRESENT_ALLOW_TEARING : 0;
        g_swap->Present(0, flags);
    }
}
