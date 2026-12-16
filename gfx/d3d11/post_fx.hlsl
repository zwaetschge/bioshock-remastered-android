// Final image pass of the Android build (post_fx.inc): contrast-adaptive sharpening, debanding with
// dither, vibrance and a light tone curve. The sharpening follows the idea of AMD FidelityFX CAS
// (weights from the local minimum and maximum), written from scratch for one 3x3 pass.
// Rebuild post_fx_shaders.inc with tools/build_post_fx.py after a change.
Texture2D<float4> src : register(t0);
cbuffer P : register(b0) {
    int2  size;  float sharp; float deband;       // sharp, deband, vibrance, curve: 0..1
    float vibrance; float curve; float seed; float pad;
};
float4 vs(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0, 0.0, 1.0);
}
float3 px(int2 p) { return saturate(src.Load(int3(clamp(p, int2(0, 0), size - 1), 0)).rgb); }
float hash(float2 p) { float3 q = frac(float3(p.xyx) * 0.1031); q += dot(q, q.yzx + 33.33); return frac((q.x + q.y) * q.z); }

float4 ps(float4 pos : SV_Position) : SV_Target {
    int2 p = int2(pos.xy);
    float3 e = px(p), c = e;
    float n = hash(pos.xy + seed * 61.7);
    float flatness = 0.0;
    if (deband > 0.0) {                            // replace by the mean of far neighbours where all of them agree
        float a = n * 6.2831853, r = 6.0 + 18.0 * hash(pos.yx + seed * 17.3), s, o;
        sincos(a, s, o);
        int2 d = int2(round(float2(o, s) * r)), q = int2(-d.y, d.x);
        float3 a0 = px(p + d), a1 = px(p - d), a2 = px(p + q), a3 = px(p - q);
        float3 m = (a0 + a1 + a2 + a3) * 0.25;
        float3 w = max(max(abs(a0 - e), abs(a1 - e)), max(abs(a2 - e), abs(a3 - e)));
        float t = deband * 5.0 / 255.0;
        flatness = 1.0 - smoothstep(t * 0.6, t, max(w.r, max(w.g, w.b)));
        c = lerp(e, m, flatness);
    }
    if (sharp > 0.0 && flatness < 1.0) {
        float3 b = px(p + int2(0, -1)), d = px(p + int2(-1, 0)), f = px(p + int2(1, 0)), h = px(p + int2(0, 1));
        float3 g = px(p + int2(-1, -1)), i = px(p + int2(1, -1)), j = px(p + int2(-1, 1)), k = px(p + int2(1, 1));
        float3 mn = min(e, min(min(b, d), min(f, h))), mx = max(e, max(max(b, d), max(f, h)));
        mn += min(mn, min(min(g, i), min(j, k))); mx += max(mx, max(max(g, i), max(j, k)));
        float3 amp = sqrt(saturate(min(mn, 2.0 - mx) / max(mx, 1e-4)));
        float3 w = amp * (-1.0 / lerp(8.0, 5.0, sharp));
        float3 s = saturate(((b + d + f + h) * w + e) / (1.0 + 4.0 * w));
        c = lerp(s, c, flatness);
    }
    if (vibrance > 0.0) {                          // dull colours gain more than vivid ones
        float l = dot(c, float3(0.2126, 0.7152, 0.0722));
        float sat = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
        c = saturate(lerp(l.xxx, c, 1.0 + vibrance * 0.6 * (1.0 - sat)));
    }
    if (curve > 0.0) c = lerp(c, c * c * (3.0 - 2.0 * c), curve * 0.5);
    if (deband > 0.0) c += (n - 0.5) / 255.0;
    return float4(saturate(c), 1.0);
}
