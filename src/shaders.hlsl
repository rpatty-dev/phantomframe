cbuffer C : register(b0) { uint W, H, GW, GH, FULL; float T; uint HUD, p1; float4 HR; }
SamplerState L : register(s0);
#ifdef E_CONV
Texture2D<float> TY : register(t0); Texture2D<float2> TUV : register(t1);
RWTexture2D<unorm float4> O : register(u0);
[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= W || id.y >= H) return;
  float y = TY[id.xy]; float2 c = TUV.SampleLevel(L, (id.xy + 0.5) / float2(W, H), 0) - 128.0/255.0;
  if (!FULL) { y = (y - 16.0/255.0) * (255.0/219.0); c *= 255.0/224.0; }
  float3 r = float3(y + 1.5748*c.y, y - 0.1873*c.x - 0.4681*c.y, y + 1.8556*c.x);   // BT.709
  O[id.xy] = float4(saturate(r), 1);
}
#endif
#ifdef E_DOWN
Texture2D<float> TY : register(t0); RWTexture2D<unorm float> O : register(u0);
[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= W/4 || id.y >= H/4) return;
  float s = 0; [unroll] for (int j = 0; j < 4; j++) [unroll] for (int i = 0; i < 4; i++) s += TY[id.xy*4 + uint2(i,j)];
  O[id.xy] = s / 16;
}
#endif
#ifdef E_ME
// Symmetric block matching on the quarter-res luma: find v so prev(p - v/2) ~= next(p + v/2) at the midpoint frame.
Texture2D<float> QA : register(t0); Texture2D<float> QB : register(t1); Texture2D<float4> MVP : register(t2);
RWTexture2D<float4> O : register(u0);
float sad16(float2 o, float2 v, float2 iq) { float s = 0;
  [unroll] for (int j = 0; j < 4; j++) [unroll] for (int i = 0; i < 4; i++) { float2 p = o + float2(i*2+1, j*2+1);
    s += abs(QA.SampleLevel(L, (p - 0.5*v)*iq, 0) - QB.SampleLevel(L, (p + 0.5*v)*iq, 0)); }
  return s * 4; }
float sad64(float2 o, float2 v, float2 iq) { float s = 0;
  [loop] for (int j = 0; j < 8; j++) [unroll] for (int i = 0; i < 8; i++) { float2 p = o + float2(i, j) + 0.5;
    s += abs(QA.SampleLevel(L, (p - 0.5*v)*iq, 0) - QB.SampleLevel(L, (p + 0.5*v)*iq, 0)); }
  return s; }
float pen(float2 v) { return 0.012 * (abs(v.x) + abs(v.y)); }
[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= GW || id.y >= GH) return;
  float2 iq = 1.0 / float2(W/4, H/4), o = id.xy * 4.0;
  float2 bv = 0; float bc = sad16(o, 0, iq) * 0.9;
  float2 pv = MVP[id.xy].xy; float pc = sad16(o, pv, iq) + pen(pv); if (pc < bc) { bc = pc; bv = pv; }
  [loop] for (int y = -16; y <= 16; y += 2) [loop] for (int x = -16; x <= 16; x += 2) {
    float2 v = float2(x, y); float c = sad16(o, v, iq) + pen(v); if (c < bc) { bc = c; bv = v; } }
  bc = sad64(o, bv, iq) + pen(bv); if (all(bv == 0)) bc *= 0.9;
  [loop] for (int k = 0; k < 2; k++) { float st = k ? 0.5 : 1.0; float2 base = bv;
    [loop] for (int dy = -1; dy <= 1; dy++) [loop] for (int dx = -1; dx <= 1; dx++) {
      if (dx == 0 && dy == 0) continue; float2 v = base + float2(dx, dy) * st;
      float c = sad64(o, v, iq) + pen(v); if (c < bc) { bc = c; bv = v; } } }
  O[id.xy] = float4(bv, bc, 0);   // vector + match cost (confidence)
}
#endif
#ifdef E_MED
Texture2D<float4> MI : register(t0); RWTexture2D<float4> O : register(u0);
[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= GW || id.y >= GH) return;
  float2 v[9]; int k = 0;
  [unroll] for (int dy = -1; dy <= 1; dy++) [unroll] for (int dx = -1; dx <= 1; dx++)
    v[k++] = MI[clamp(int2(id.xy) + int2(dx, dy), int2(0,0), int2(GW-1, GH-1))].xy;
  int b = 4; float bd = 1e9;
  [unroll] for (int a = 0; a < 9; a++) { float d = 0; [unroll] for (int c = 0; c < 9; c++) d += length(v[a] - v[c]);
    if (d < bd) { bd = d; b = a; } }
  O[id.xy] = float4(v[b], MI[id.xy].z, 0);
}
#endif
#if defined(E_WARP) || defined(E_PS)
// Frame at time T in (0,1) between A and B. Falls back to the real frame wherever motion is untrustworthy:
// static pixels (HUD/text), the minimap rect, low-confidence blocks (map screens), occlusions.
// Shared by the compute pass (scaled output) and the pixel shader (1:1 output, no intermediate texture).
Texture2D<float4> RA : register(t0); Texture2D<float4> RB : register(t1); Texture2D<float4> MV : register(t2);
float mx3(float3 v) { return max(v.x, max(v.y, v.z)); }
float3 warpAt(uint2 id) {
  float2 p = id + 0.5, inv = 1.0 / float2(W, H);
  float4 m = MV.SampleLevel(L, ((p - 8.0) / 16.0) / float2(GW, GH), 0);
  float2 v = m.xy * 4.0, qa = (p - v*T)*inv, qb = (p + v*(1-T))*inv;
  float3 A0 = RA[id].rgb, B0 = RB[id].rgb, nearest = T < 0.5 ? A0 : B0;
  float3 a = RA.SampleLevel(L, qa, 0).rgb, b = RB.SampleLevel(L, qb, 0).rgb;
  float3 w = lerp(a, b, T);
  w = lerp(w, lerp(A0, B0, T), saturate((mx3(abs(a - b)) - 0.08) * 5.0));    // occlusion
  w = lerp(nearest, w, saturate((14.0 - m.z) / 6.0));                         // only truly failed matches
  if (HUD) {
    // a pixel identical in both frames is overlay (HUD/text): never move it
    w = lerp(B0, w, saturate((mx3(abs(A0 - B0)) - 0.015) * 30.0));
    // and never drag such static pixels onto moving ones (stops HUD "ghost copies")
    if (dot(v, v) > 2.0) {
      float sa = mx3(abs(RA.SampleLevel(L, qa, 0).rgb - RB.SampleLevel(L, qa, 0).rgb));
      float sb = mx3(abs(RA.SampleLevel(L, qb, 0).rgb - RB.SampleLevel(L, qb, 0).rgb));
      float stat = 1 - saturate((min(sa, sb) - 0.015) * 30.0);           // sample sits on a static (HUD) pixel
      float diff = saturate((mx3(abs(a - b)) - 0.05) * 10.0);            // ...and the two samples disagree
      w = lerp(w, lerp(A0, B0, T), stat * diff);
    }
    float2 n = p * inv; if (all(n >= HR.xy) && all(n <= HR.zw)) w = B0;     // minimap
  }
  return w;
}
#endif
#ifdef E_WARP
RWTexture2D<unorm float4> O : register(u0);
[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= W || id.y >= H) return;
  O[id.xy] = float4(warpAt(id.xy), 1);
}
#endif
#ifdef E_VS
void main(uint i : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD) {
  uv = float2((i << 1) & 2, i & 2); pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); }
#endif
#ifdef E_PS
cbuffer V : register(b1) { float VON, VSTR, VRAD, VSOFT, VASP, WARP, v1, v2; }
// WARP = 0: show RA as-is.  WARP = 1: generate the in-between frame right here (output is ~1:1 with the source).
// Vignette remover: same model as the game's pass (aspect-corrected radial distance, inner radius -> falloff),
// divided back out in linear light.
float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target {
  float3 c = WARP > 0.5 ? warpAt(min(uint2(uv * float2(W, H)), uint2(W - 1, H - 1))) : RA.SampleLevel(L, uv, 0).rgb;
  if (VON > 0.5) {
    float2 d = (uv - 0.5) * float2(VASP, 1);
    float r = length(d) / length(float2(VASP, 1) * 0.5);          // 0 centre .. 1 corner
    float v = 1 - VSTR * smoothstep(VRAD * (1 - VSOFT), VRAD, r);
    c = pow(saturate(pow(c, 2.2) / max(v, 0.15)), 1 / 2.2);
  }
  return float4(c, 1); }
#endif