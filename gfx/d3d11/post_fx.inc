// Final image pass, drawn over the back buffer right before Present (post_fx.hlsl).
// BSR_FX="<sharpen> <deband> <vibrance> <curve>", each 0..100; unset or all 0 = off, at no cost.
// "setprop debug.bsr.fx '50 60 20 10'" changes it while the game runs, to compare settings.
#include <d3d11_1.h>
#include "post_fx_shaders.inc"
namespace {
struct PostFx {
    int v[4] = {}; bool failed = false, ready = false;
    ID3DDeviceContextState* state = nullptr;
    ID3D11VertexShader* vs = nullptr; ID3D11PixelShader* ps = nullptr; ID3D11Buffer* cb = nullptr;
    ID3D11RasterizerState* rs = nullptr; ID3D11DepthStencilState* dss = nullptr;
    ID3D11Texture2D* copy = nullptr; ID3D11ShaderResourceView* srv = nullptr;
    uint32_t w = 0, h = 0; DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
} g_fx;
void fx_parse(const char* s) {
    int n[4] = {}; if (s) sscanf(s, "%d %d %d %d", &n[0], &n[1], &n[2], &n[3]);
    for (int i = 0; i < 4; i++) g_fx.v[i] = n[i] < 0 ? 0 : n[i] > 100 ? 100 : n[i];
    TM_INFO("image pass: sharpen %d, deband %d, vibrance %d, curve %d", g_fx.v[0], g_fx.v[1], g_fx.v[2], g_fx.v[3]);
}
void fx_settings() {
    static bool init;
    if (!init) { init = true; const char* e = getenv("BSR_FX"); if (e && *e) fx_parse(e); }
#ifdef __ANDROID__
    static char last[PROP_VALUE_MAX]; char now[PROP_VALUE_MAX] = "";
    if (__system_property_get("debug.bsr.fx", now) > 0 && strcmp(now, last)) { strcpy(last, now); fx_parse(now); }
#endif
}
bool fx_create(ID3D11Device* dev) {
    ID3D11Device1* dev1 = nullptr; D3D_FEATURE_LEVEL fl = dev->GetFeatureLevel();
    if (FAILED(dev->QueryInterface(__uuidof(ID3D11Device1), (void**)&dev1))) return false;
    HRESULT hr = dev1->CreateDeviceContextState(0, &fl, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device1), nullptr, &g_fx.state);
    dev1->Release();
    if (FAILED(hr)) return false;
    D3D11_BUFFER_DESC bd{}; bd.ByteWidth = 32; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_RASTERIZER_DESC rd{}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    D3D11_DEPTH_STENCIL_DESC dd{};
    return SUCCEEDED(dev->CreateVertexShader(post_fx_vs, sizeof post_fx_vs, nullptr, &g_fx.vs))
        && SUCCEEDED(dev->CreatePixelShader(post_fx_ps, sizeof post_fx_ps, nullptr, &g_fx.ps))
        && SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &g_fx.cb))
        && SUCCEEDED(dev->CreateRasterizerState(&rd, &g_fx.rs))
        && SUCCEEDED(dev->CreateDepthStencilState(&dd, &g_fx.dss));
}
bool fx_copy_texture(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC& bb) {
    if (g_fx.srv && g_fx.w == bb.Width && g_fx.h == bb.Height && g_fx.fmt == bb.Format) return true;
    if (g_fx.srv) { g_fx.srv->Release(); g_fx.srv = nullptr; }
    if (g_fx.copy) { g_fx.copy->Release(); g_fx.copy = nullptr; }
    D3D11_TEXTURE2D_DESC td{}; td.Width = bb.Width; td.Height = bb.Height; td.MipLevels = 1; td.ArraySize = 1; td.Format = bb.Format;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &g_fx.copy)) || FAILED(dev->CreateShaderResourceView(g_fx.copy, nullptr, &g_fx.srv))) return false;
    g_fx.w = bb.Width; g_fx.h = bb.Height; g_fx.fmt = bb.Format;
    TM_INFO("image pass: %ux%u, format %d", bb.Width, bb.Height, (int)bb.Format);
    return true;
}
}
static void fx_present(IDXGISwapChain* sc, ID3D11DeviceContext* ctx) {
    fx_settings();
    if (!(g_fx.v[0] | g_fx.v[1] | g_fx.v[2] | g_fx.v[3]) || g_fx.failed || !ctx) return;
    ID3D11Texture2D* bb = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext1* c1 = nullptr; ID3D11RenderTargetView* rtv = nullptr;
    bool ok = false;
    if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb))) {
        D3D11_TEXTURE2D_DESC d; bb->GetDesc(&d);
        ctx->GetDevice(&dev);
        if (!g_fx.ready) g_fx.ready = fx_create(dev);
        if (g_fx.ready && d.SampleDesc.Count == 1 && fx_copy_texture(dev, d)
            && SUCCEEDED(ctx->QueryInterface(__uuidof(ID3D11DeviceContext1), (void**)&c1))
            && SUCCEEDED(dev->CreateRenderTargetView(bb, nullptr, &rtv))) {
            struct { int32_t w, h; float f[6]; } k = { (int32_t)d.Width, (int32_t)d.Height, {
                g_fx.v[0] / 100.0f, g_fx.v[1] / 100.0f, g_fx.v[2] / 100.0f, g_fx.v[3] / 100.0f,
                (float)(g_present_count.load(std::memory_order_relaxed) & 63u) / 64.0f, 0.0f } };
            ID3DDeviceContextState* game = nullptr;
            c1->SwapDeviceContextState(g_fx.state, &game);      // the game's whole pipeline state is put back below
            c1->CopyResource(g_fx.copy, bb);
            c1->UpdateSubresource(g_fx.cb, 0, nullptr, &k, 0, 0);
            D3D11_VIEWPORT vp{ 0, 0, (float)d.Width, (float)d.Height, 0, 1 };
            c1->OMSetRenderTargets(1, &rtv, nullptr); c1->OMSetDepthStencilState(g_fx.dss, 0);
            c1->RSSetState(g_fx.rs); c1->RSSetViewports(1, &vp);
            c1->IASetInputLayout(nullptr); c1->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            c1->VSSetShader(g_fx.vs, nullptr, 0); c1->PSSetShader(g_fx.ps, nullptr, 0);
            c1->PSSetConstantBuffers(0, 1, &g_fx.cb); c1->PSSetShaderResources(0, 1, &g_fx.srv);
            c1->Draw(3, 0);
            ID3D11RenderTargetView* none = nullptr; c1->OMSetRenderTargets(1, &none, nullptr);
            c1->SwapDeviceContextState(game, nullptr);
            if (game) game->Release();
            ok = true;
        }
    }
    if (rtv) rtv->Release();
    if (c1) c1->Release();
    if (dev) dev->Release();
    if (bb) bb->Release();
    if (!ok) { g_fx.failed = true; TM_WARN("image pass: not available, off"); }
}
