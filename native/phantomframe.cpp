// PhantomFrame - low-latency capture card viewer with GPU motion-compensated 30->60fps frame generation.
// Win32 + Media Foundation (capture) + D3D11 compute (framegen) + WASAPI (audio passthrough).
// Keys: F11 / Alt+Enter / double-click = fullscreen, F = framegen on/off, T = tearing (lowest latency),
//       R = full/limited range, Esc = quit.
// Args: --list  --dev N  --mode N  --audio "name part"  --noaudio
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <d3dcompiler.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <timeapi.h>
#include <urlmon.h>
#include "version.h"
#include <d2d1_1.h>
#include <dwrite.h>
#include <cmath>
#include <cstdio>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>
#include <mutex>
#include <thread>
#include <atomic>
#include <algorithm>
#include <initializer_list>

static const GUID kLowLatency = {0x9c27891a,0xed7a,0x40e1,{0x88,0xe8,0xb2,0x27,0x27,0xa0,0x24,0xee}};
static const PROPERTYKEY kFriendlyName = {{0xa45c254e,0xdf1c,0x4efd,{0x80,0x20,0x67,0xd1,0x46,0xa8,0x50,0xe0}},14};
static const GUID kCLSID_MMDevEnum = {0xBCDE0395,0xE52F,0x467C,{0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E}};
static const GUID kIID_MMDevEnum = {0xA95664D2,0x9614,0x4F35,{0xA7,0x46,0xDE,0x8D,0xB6,0x36,0x17,0xE6}};
static const GUID kIID_AudioClient = {0x1CB9AD4C,0xDBFA,0x4c32,{0xB1,0x78,0xC2,0xF5,0x68,0xA7,0x03,0xB2}};
static const GUID kIID_AudioCapture = {0xC8ADBD64,0xE71E,0x48a0,{0xA4,0xDE,0x18,0x5C,0x39,0x5C,0xD3,0x17}};
static const GUID kIID_AudioRender = {0xF294ACFC,0x3146,0x4483,{0xA7,0xBF,0xAD,0xDC,0xA7,0xC2,0x60,0xE2}};
static const DWORD VSTREAM = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;

static HWND gWnd;
static std::atomic<bool> gQuit{false}, gResize{false}, gFG{true}, gTear{false}, gFullRange{false};
static bool gTearOK = false;
static UINT W, H; static double gFps;
static IMFSourceReader* gReader;
static std::wstring gVidName;
static HANDLE gEv;
static LARGE_INTEGER gQpf;
struct Ev { int t; float x, y; };   // 0 move, 1 down, 2 up (client px)
static std::mutex gEvM; static std::vector<Ev> gEvQ;
static std::atomic<bool> gMenuKey{false}, gMenuOpen{false}, gUiHot{false}, gIsFull{false}, gStats{false}, gVig{false}, gHud{true}, gLS{false};
static std::atomic<double> gLastMove{0};
static std::atomic<int> gFpsSel{3};   // 0=30 1=60 2=120 3=max (display refresh)
static float gVigStr = 0.35f, gVigRad = 0.8f, gVigSoft = 0.6f, gInFps, gOutFps;
static wchar_t gIni[MAX_PATH];
static const char* APP_VERSION = PF_VERSION;
#define PF_REPO L"rpatty-dev/phantomframe"
static std::atomic<int> gUpd{0};          // 0 idle 1 checking 2 up to date 3 downloading 4 ready 5 failed 6 installing
static std::atomic<bool> gAutoUpd{true};
static std::mutex gUpdM; static std::wstring gUpdTag, gUpdFile;
struct Shared { std::mutex m; std::vector<uint8_t> buf; bool fresh = false, afterDup = false; int dups = 0; double t = 0; } S;

static void die(const wchar_t* msg, HRESULT hr = 0) {
    wchar_t b[512]; swprintf(b, 512, L"%ls\n(0x%08X)", msg, (unsigned)hr);
    MessageBoxW(nullptr, b, L"PhantomFrame", MB_ICONERROR); ExitProcess(1);
}
#define HR(x, m) do { HRESULT _h = (x); if (FAILED(_h)) die(m, _h); } while (0)
static std::wstring appDir() {
    const wchar_t* a = _wgetenv(L"APPDATA"); std::wstring d = std::wstring(a ? a : L".") + L"\\PhantomFrame";
    CreateDirectoryW(d.c_str(), nullptr); return d;
}
static void logf(const char* fmt, ...) {
    static FILE* f = _wfopen((appDir() + L"\\phantomframe.log").c_str(), L"w"); if (!f) return;
    va_list a; va_start(a, fmt); vfprintf(f, fmt, a); va_end(a); fputc(10, f); fflush(f);
}
static double now() { LARGE_INTEGER c; QueryPerformanceCounter(&c); return (double)c.QuadPart / gQpf.QuadPart; }

// ---------------------------------------------------------------- capture
static void openCapture(int dev, int mode, bool list) {
    HR(MFStartup(MF_VERSION), L"MFStartup failed");
    IMFAttributes* a; MFCreateAttributes(&a, 1);
    a->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    IMFActivate** devs = nullptr; UINT32 n = 0;
    HR(MFEnumDeviceSources(a, &devs, &n), L"Could not enumerate video devices");
    if (!n) die(L"No video capture devices found. Is the capture card plugged in?");
    for (UINT32 i = 0; i < n; i++) {
        WCHAR* nm; UINT32 l;
        devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &nm, &l);
        if (list) wprintf(L"dev %u: %ls\n", i, nm);
        if ((int)i == dev || (dev < 0 && i == 0)) gVidName = nm;
        CoTaskMemFree(nm);
    }
    if (dev < 0 || dev >= (int)n) dev = 0;
    IMFMediaSource* src;
    HR(devs[dev]->ActivateObject(IID_PPV_ARGS(&src)), L"Could not open capture device (in use by OBS/another app?)");
    IMFAttributes* ra; MFCreateAttributes(&ra, 2);
    ra->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    ra->SetUINT32(kLowLatency, TRUE);
    HR(MFCreateSourceReaderFromMediaSource(src, ra, &gReader), L"Could not create source reader");

    // Pick mode: >=50fps first (lets us detect the console's duplicated 30fps frames), then resolution, then uncompressed.
    int best = -1; double bestScore = -1;
    if (list) wprintf(L"modes for dev %d (%ls):\n", dev, gVidName.c_str());
    for (DWORD i = 0;; i++) {
        IMFMediaType* t; if (FAILED(gReader->GetNativeMediaType(VSTREAM, i, &t))) break;
        GUID sub; UINT64 fs = 0, fr = 0;
        t->GetGUID(MF_MT_SUBTYPE, &sub); t->GetUINT64(MF_MT_FRAME_SIZE, &fs); t->GetUINT64(MF_MT_FRAME_RATE, &fr);
        UINT w = (UINT)(fs >> 32), h = (UINT)fs; double fps = (UINT)fr ? (double)(fr >> 32) / (UINT)fr : 0;
        bool raw = sub == MFVideoFormat_NV12 || sub == MFVideoFormat_YUY2;
        char cc[5] = {}; memcpy(cc, &sub.Data1, 4); for (char& c : cc) if (c && (c < 32 || c > 126)) c = '?';
        if (list) wprintf(L"  mode %u: %ux%u @ %.2f %hs\n", i, w, h, fps, cc);
        double sc = (fps >= 50 ? 1e12 : 0) + (double)w * h * 10 + (raw ? 5 : 0) + fps * 0.01;
        if (sc > bestScore) { bestScore = sc; best = (int)i; }
        t->Release();
    }
    if (best < 0) die(L"Capture device reports no video modes");
    if (mode < 0) mode = best;
    if (list) { wprintf(L"auto-selected mode: %d\n", best); return; }

    IMFMediaType* nt; HR(gReader->GetNativeMediaType(VSTREAM, mode, &nt), L"Invalid --mode");
    HR(gReader->SetCurrentMediaType(VSTREAM, nullptr, nt), L"Could not set capture mode");
    UINT64 fs = 0, fr = 0; nt->GetUINT64(MF_MT_FRAME_SIZE, &fs); nt->GetUINT64(MF_MT_FRAME_RATE, &fr);
    IMFMediaType* ot; MFCreateMediaType(&ot);
    ot->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); ot->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    ot->SetUINT64(MF_MT_FRAME_SIZE, fs); ot->SetUINT64(MF_MT_FRAME_RATE, fr);
    HR(gReader->SetCurrentMediaType(VSTREAM, nullptr, ot), L"Capture device cannot deliver NV12");
    W = (UINT)(fs >> 32) & ~3u; H = (UINT)fs & ~3u;
    gFps = (UINT)fr ? (double)(fr >> 32) / (UINT)fr : 30;
    gReader->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    gReader->SetStreamSelection(VSTREAM, TRUE);
    logf("capture: %ls mode %d %ux%u @ %.2f", gVidName.c_str(), mode, W, H, gFps);
}

static void captureThread() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    const size_t sz = (size_t)W * H * 3 / 2;
    std::vector<uint8_t> back(sz), sig, prevSig; bool lastDup = false;
    while (!gQuit) {
        DWORD si, fl; LONGLONG ts; IMFSample* s = nullptr;
        HRESULT hr = gReader->ReadSample(VSTREAM, 0, &si, &fl, &ts, &s);
        if (FAILED(hr) || (fl & MF_SOURCE_READERF_ENDOFSTREAM)) die(L"Capture stopped (device unplugged?)", hr);
        if (!s) continue;
        static int nS = 0; if (nS++ < 3) logf("sample %d", nS);
        IMFMediaBuffer* mb = nullptr;
        if (FAILED(s->ConvertToContiguousBuffer(&mb))) { s->Release(); continue; }
        BYTE* p = nullptr; LONG pitch = (LONG)W; DWORD len = 0; IMF2DBuffer* b2 = nullptr;
        if (SUCCEEDED(mb->QueryInterface(IID_PPV_ARGS(&b2))) && SUCCEEDED(b2->Lock2D(&p, &pitch)) && pitch > 0) {}
        else { if (b2) { b2->Release(); b2 = nullptr; } pitch = (LONG)W; mb->Lock(&p, nullptr, &len); }
        back.resize(sz);
        for (UINT y = 0; y < H; y++) memcpy(&back[(size_t)y * W], p + (size_t)y * pitch, W);
        const BYTE* uv = p + (size_t)pitch * H;
        for (UINT y = 0; y < H / 2; y++) memcpy(&back[(size_t)W * H + (size_t)y * W], uv + (size_t)y * pitch, W);
        if (b2) { b2->Unlock2D(); b2->Release(); } else mb->Unlock();
        mb->Release(); s->Release();
        double arr = now(), tEst = arr;
        {
            static double minOff = 1e18, lastTs = -1; double tsS = ts / 1e7;
            if (ts > 0 && tsS > lastTs) {
                minOff = std::min(minOff + 1e-5, arr - tsS);      // lowest observed latency, slowly re-tracked
                tEst = tsS + minOff; lastTs = tsS;
            } else { minOff = 1e18; lastTs = -1; }
        }

        // duplicate-frame detection on a sparse luma grid
        sig.clear();
        for (UINT y = 4; y < H; y += 8) for (UINT x = 4; x < W; x += 8) sig.push_back(back[(size_t)y * W + x]);
        bool dup = false;
        if (prevSig.size() == sig.size()) {
            uint64_t d = 0; for (size_t i = 0; i < sig.size(); i++) d += (uint64_t)abs((int)sig[i] - (int)prevSig[i]);
            dup = d < sig.size() / 4; // mean abs diff < 0.25
        }
        sig.swap(prevSig);
        {
            std::lock_guard<std::mutex> l(S.m);
            if (!dup) { S.buf.swap(back); S.fresh = true; S.afterDup = lastDup; S.t = tEst; }
            else S.dups++;
        }
        lastDup = dup;
        { static int tot = 0, nd = 0, secs = 0; static double t0 = now(); tot++; nd += dup;
          if (now() - t0 >= 1 && secs < 5) { logf("capture/s: %d frames, %d repeats", tot, nd); tot = nd = 0; t0 = now(); secs++; } }
        SetEvent(gEv);
    }
}

// ---------------------------------------------------------------- audio passthrough
static std::wstring lower(std::wstring s) { for (auto& c : s) c = (wchar_t)towlower(c); return s; }
static void audioThread(std::wstring want) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(kCLSID_MMDevEnum, nullptr, CLSCTX_ALL, kIID_MMDevEnum, (void**)&en))) return;
    IMMDeviceCollection* col; if (FAILED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col))) return;
    std::vector<std::wstring> toks; std::wstring cur;
    static const wchar_t* skip[] = {L"video", L"audio", L"device", L"digital", L"interface", L"input", L"usb", L"the"};
    for (wchar_t c : lower(gVidName) + L" ") {
        if (iswalnum(c)) cur += c;
        else { bool ok = cur.size() >= 3; for (auto s : skip) if (cur == s) ok = false; if (ok) toks.push_back(cur); cur.clear(); }
    }
    UINT n = 0; col->GetCount(&n); IMMDevice* cap = nullptr; int bestSc = 0;
    for (UINT i = 0; i < n; i++) {
        IMMDevice* d; col->Item(i, &d); IPropertyStore* ps;
        if (FAILED(d->OpenPropertyStore(STGM_READ, &ps))) continue;
        PROPVARIANT v; PropVariantInit(&v); ps->GetValue(kFriendlyName, &v);
        std::wstring nm = lower(v.vt == VT_LPWSTR ? v.pwszVal : L""); PropVariantClear(&v); ps->Release();
        int sc = 0; logf("audio endpoint: %ls", nm.c_str());
        if (!want.empty()) sc = nm.find(lower(want)) != std::wstring::npos ? 100 : 0;
        else for (auto& t : toks) if (nm.find(t) != std::wstring::npos) sc++;
        if (want.empty() && !sc && nm.find(L"microphone") == std::wstring::npos)   // generic capture-card audio names
            for (auto k : {L"digital audio interface", L"usb digital audio", L"hdmi", L"capture", L"line"})
                if (nm.find(k) != std::wstring::npos) { sc = 1; break; }
        if (sc > bestSc) { bestSc = sc; cap = d; logf("audio: picked %ls", nm.c_str()); }
    }
    if (!cap) { logf("audio: no matching capture endpoint (use --audio)"); return; }
    IMMDevice* outDev; if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &outDev))) return;
    IAudioClient *ci, *ro;
    if (FAILED(cap->Activate(kIID_AudioClient, CLSCTX_ALL, nullptr, (void**)&ci))) return;
    if (FAILED(outDev->Activate(kIID_AudioClient, CLSCTX_ALL, nullptr, (void**)&ro))) return;
    WAVEFORMATEX* f; ci->GetMixFormat(&f);
    logf("audio fmt: %u Hz %u ch %u bit tag %u", (unsigned)f->nSamplesPerSec, f->nChannels, f->wBitsPerSample, f->wFormatTag);
    HRESULT ah = ci->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, f, nullptr);
    if (FAILED(ah)) { logf("audio: capture init failed %08X", (unsigned)ah); return; }
    if (FAILED(ro->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                              500000, 0, f, nullptr))) { logf("audio: render init failed"); return; }
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr); ci->SetEventHandle(ev);
    IAudioCaptureClient* cc; IAudioRenderClient* rc;
    ci->GetService(kIID_AudioCapture, (void**)&cc); ro->GetService(kIID_AudioRender, (void**)&rc);
    UINT32 rbuf; ro->GetBufferSize(&rbuf);
    const UINT32 maxQueued = f->nSamplesPerSec * 30 / 1000, bpf = f->nBlockAlign; // cap latency at ~30ms
    DWORD task = 0; AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    ci->Start(); ro->Start(); logf("audio running");
    int aw = 0, ap = 0; double at = now();
    while (!gQuit) {
        if (now() - at >= 1) { static int n = 0; if (n++ < 5) logf("audio/s: %d frames, %d non-silent packets", aw, ap); aw = ap = 0; at = now(); }
        if (WaitForSingleObject(ev, 200) != WAIT_OBJECT_0) continue;
        UINT32 pk;
        while (SUCCEEDED(cc->GetNextPacketSize(&pk)) && pk) {
            BYTE* d; UINT32 fr; DWORD fl;
            if (FAILED(cc->GetBuffer(&d, &fr, &fl, nullptr, nullptr))) break;
            UINT32 pad = 0; ro->GetCurrentPadding(&pad);
            if (pad < maxQueued) {
                UINT32 nf = std::min(fr, rbuf - pad); BYTE* o;
                if (nf && SUCCEEDED(rc->GetBuffer(nf, &o))) {
                    if (fl & AUDCLNT_BUFFERFLAGS_SILENT) rc->ReleaseBuffer(nf, AUDCLNT_BUFFERFLAGS_SILENT);
                    else { memcpy(o, d, (size_t)nf * bpf); rc->ReleaseBuffer(nf, 0); }
                }
            }
            cc->ReleaseBuffer(fr); aw += fr; ap += !(fl & AUDCLNT_BUFFERFLAGS_SILENT);
        }
    }
}

// ---------------------------------------------------------------- GPU
static const char* kHLSL = R"(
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
#ifdef E_WARP
// Frame at time T in (0,1) between A and B. Falls back to the real frame wherever motion is untrustworthy:
// static pixels (HUD/text), the minimap rect, low-confidence blocks (map screens), occlusions.
Texture2D<float4> RA : register(t0); Texture2D<float4> RB : register(t1); Texture2D<float4> MV : register(t2);
RWTexture2D<unorm float4> O : register(u0);
float mx3(float3 v) { return max(v.x, max(v.y, v.z)); }
[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= W || id.y >= H) return;
  float2 p = id.xy + 0.5, inv = 1.0 / float2(W, H);
  float4 m = MV.SampleLevel(L, ((p - 8.0) / 16.0) / float2(GW, GH), 0);
  float2 v = m.xy * 4.0, qa = (p - v*T)*inv, qb = (p + v*(1-T))*inv;
  float3 A0 = RA[id.xy].rgb, B0 = RB[id.xy].rgb, nearest = T < 0.5 ? A0 : B0;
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
  O[id.xy] = float4(w, 1);
}
#endif
#ifdef E_VS
void main(uint i : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD) {
  uv = float2((i << 1) & 2, i & 2); pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); }
#endif
#ifdef E_PS
Texture2D<float4> SRC : register(t0);
cbuffer V : register(b1) { float VON, VSTR, VRAD, VSOFT, VASP, v0, v1, v2; }
// Vignette remover: same model as the game's pass (aspect-corrected radial distance, inner radius -> falloff),
// divided back out in linear light.
float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target {
  float3 c = SRC.SampleLevel(L, uv, 0).rgb;
  if (VON > 0.5) {
    float2 d = (uv - 0.5) * float2(VASP, 1);
    float r = length(d) / length(float2(VASP, 1) * 0.5);          // 0 centre .. 1 corner
    float v = 1 - VSTR * smoothstep(VRAD * (1 - VSOFT), VRAD, r);
    c = pow(saturate(pow(c, 2.2) / max(v, 0.15)), 1 / 2.2);
  }
  return float4(c, 1); }
#endif
)";

static ID3D11Buffer *gCB, *gCBV; static ID3D11SamplerState* gSmp;
static ID3D11Device* D; static ID3D11DeviceContext* C; static IDXGISwapChain1* SC;
static ID3D11RenderTargetView* rtv; static UINT bw, bh, scFlags;
static ID3D11VertexShader* vs; static ID3D11PixelShader* ps; static int outN;

static ID3DBlob* compile(const char* def, const char* target) {
    D3D_SHADER_MACRO m[] = {{def, "1"}, {nullptr, nullptr}};
    ID3DBlob *b = nullptr, *e = nullptr;
    HRESULT hr = D3DCompile(kHLSL, strlen(kHLSL), def, m, nullptr, "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &e);
    if (FAILED(hr)) { if (e) MessageBoxA(nullptr, (char*)e->GetBufferPointer(), def, 0); die(L"Shader compile failed", hr); }
    return b;
}
static ID3D11ComputeShader* cs(const char* def) {
    logf("compiling %s", def);
    ID3DBlob* b = compile(def, "cs_5_0"); ID3D11ComputeShader* s;
    HR(D->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s), L"CreateComputeShader"); return s;
}
struct Tex { ID3D11Texture2D* t; ID3D11ShaderResourceView* s; ID3D11UnorderedAccessView* u; };
static Tex mk(UINT w, UINT h, DXGI_FORMAT f, bool uav) {
    D3D11_TEXTURE2D_DESC d = {w, h, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT,
                              D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0u), 0, 0};
    Tex r = {}; HR(D->CreateTexture2D(&d, nullptr, &r.t), L"CreateTexture2D");
    D->CreateShaderResourceView(r.t, nullptr, &r.s);
    if (uav) { D->CreateUnorderedAccessView(r.t, nullptr, &r.u); float z[4] = {}; C->ClearUnorderedAccessViewFloat(r.u, z); }
    return r;
}
static void run(ID3D11ComputeShader* s, std::initializer_list<ID3D11ShaderResourceView*> in, ID3D11UnorderedAccessView* u, UINT x, UINT y) {
    ID3D11ShaderResourceView* v[3] = {}; int i = 0; for (auto p : in) v[i++] = p;
    C->CSSetShader(s, nullptr, 0); C->CSSetConstantBuffers(0, 1, &gCB); C->CSSetSamplers(0, 1, &gSmp); C->CSSetShaderResources(0, 3, v); C->CSSetUnorderedAccessViews(0, 1, &u, nullptr);
    C->Dispatch((x + 7) / 8, (y + 7) / 8, 1);
    ID3D11ShaderResourceView* z[3] = {}; ID3D11UnorderedAccessView* zu = nullptr;
    C->CSSetShaderResources(0, 3, z); C->CSSetUnorderedAccessViews(0, 1, &zu, nullptr);
}
// ---------------------------------------------------------------- settings / overlay UI (Direct2D + DirectWrite)
static const GUID kCLSID_Blur = {0x1feb6d69,0x2fe6,0x4ac9,{0x8c,0x58,0x1d,0x7f,0x93,0xe7,0xa6,0xa5}};
static ID3D11Texture2D *gBB, *backCopy;
static ID2D1Factory1* d2f; static ID2D1DeviceContext* dc; static ID2D1Bitmap1 *d2Target, *d2Back;
static ID2D1SolidColorBrush* br; static ID2D1Effect* blur;
static IDWriteTextFormat *fTitle, *fLabel, *fValue, *fCenter, *fSmall, *fCap, *fNote, *fMark;

static void saveIni() {
    wchar_t b[32];
    auto w = [&](const wchar_t* k, double v) { swprintf(b, 32, L"%g", v); WritePrivateProfileStringW(L"PhantomFrame", k, b, gIni); };
    w(L"framegen", gFG.load()); w(L"tearing", gTear.load()); w(L"fullrange", gFullRange.load()); w(L"stats", gStats.load());
    w(L"protect_hud", gHud.load()); w(L"fullscreen", gIsFull.load()); w(L"output_fps", gFpsSel.load()); w(L"external_fg", gLS.load()); w(L"auto_update", gAutoUpd.load());
    w(L"vignette", gVig.load()); w(L"vig_strength", gVigStr); w(L"vig_radius", gVigRad); w(L"vig_softness", gVigSoft);
}
static void loadIni() {
    auto r = [&](const wchar_t* k, double d) { wchar_t b[32]; GetPrivateProfileStringW(L"PhantomFrame", k, L"", b, 32, gIni); return b[0] ? _wtof(b) : d; };
    gFG = r(L"framegen", 1) != 0; gTear = r(L"tearing", 0) != 0; gFullRange = r(L"fullrange", 0) != 0; gStats = r(L"stats", 0) != 0;
    gHud = r(L"protect_hud", 1) != 0; gFpsSel = std::max(0, std::min(3, (int)r(L"output_fps", 3))); gLS = r(L"external_fg", 0) != 0; gAutoUpd = r(L"auto_update", 1) != 0;
    gVig = r(L"vignette", 0) != 0; gVigStr = (float)r(L"vig_strength", 0.35); gVigRad = (float)r(L"vig_radius", 0.8); gVigSoft = (float)r(L"vig_softness", 0.6);
}

static bool inR(D2D1_RECT_F r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
static void col(float r, float g, float b, float a) { D2D1_COLOR_F c = {r, g, b, a}; br->SetColor(&c); }
static void rrect(D2D1_RECT_F r, float rad) { D2D1_ROUNDED_RECT q = {r, rad, rad}; dc->FillRoundedRectangle(&q, br); }
static void circle(float x, float y, float rad) { D2D1_ELLIPSE e = {{x, y}, rad, rad}; dc->FillEllipse(&e, br); }
static void txt(const wchar_t* s, IDWriteTextFormat* f, D2D1_RECT_F r) {
    dc->DrawText(s, (UINT32)wcslen(s), f, &r, br, D2D1_DRAW_TEXT_OPTIONS_NONE, DWRITE_MEASURING_MODE_NATURAL);
}
static float approach(float v, float t, float k) { return v + (t - v) * k; }
static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static float easeOutBack(float t) { const float c = 1.4f; t -= 1; return 1 + t * t * ((c + 1) * t + c); }

struct UIState { bool open = false, down = false, busy = false; float anim = 0, home = 0, mx = -1e4f, my = -1e4f, sw[10] = {}; int active = 0; double tLast = 0; } U;
static void setMenu(bool o) { if (U.open && !o) saveIni(); U.open = o; gMenuOpen = o; }


// ---------------------------------------------------------------- auto-update (GitHub releases)
static std::vector<int> verKey(const std::string& v) {
    std::vector<int> r; int cur = -1;
    for (char c : v) { if (c >= '0' && c <= '9') cur = (cur < 0 ? 0 : cur) * 10 + (c - '0'); else if (cur >= 0) { r.push_back(cur); cur = -1; } }
    if (cur >= 0) r.push_back(cur); return r;
}
static std::string jsonStr(const std::string& j, size_t from) {
    size_t c = j.find(':', from); if (c == std::string::npos) return "";
    size_t q = j.find('"', c + 1); if (q == std::string::npos) return "";
    size_t e = j.find('"', q + 1); return e == std::string::npos ? "" : j.substr(q + 1, e - q - 1);
}
static void updateThread() {
    gUpd = 1;
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    std::wstring jf = std::wstring(tmp) + L"phantomframe_latest.json";
    wchar_t url[256];
    swprintf(url, 256, L"https://api.github.com/repos/" PF_REPO L"/releases/latest?nocache=%llu", (unsigned long long)GetTickCount64());
    if (FAILED(URLDownloadToFileW(nullptr, url, jf.c_str(), 0, nullptr))) { logf("update: check failed"); gUpd = 5; return; }
    std::string j;
    if (FILE* f = _wfopen(jf.c_str(), L"rb")) { char b[4096]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) j.append(b, n); fclose(f); }
    DeleteFileW(jf.c_str());
    size_t tp = j.find("\"tag_name\""); std::string tag = tp == std::string::npos ? "" : jsonStr(j, tp);
    if (tag.empty()) { logf("update: no tag in response"); gUpd = 5; return; }
    { std::lock_guard<std::mutex> l(gUpdM); gUpdTag.assign(tag.begin(), tag.end()); }
    if (verKey(tag) <= verKey(APP_VERSION)) { logf("update: up to date (latest %s)", tag.c_str()); gUpd = 2; return; }
    std::string dl;
    for (size_t p = j.find("\"browser_download_url\""); p != std::string::npos; p = j.find("\"browser_download_url\"", p + 1)) {
        std::string u = jsonStr(j, p);
        if (u.size() > 23 && u.compare(u.size() - 23, 23, "/PhantomFrame-Setup.exe") == 0) { dl = u; break; }
    }
    if (dl.empty()) { logf("update: %s has no installer asset", tag.c_str()); gUpd = 5; return; }
    gUpd = 3;
    std::wstring out = std::wstring(tmp) + L"PhantomFrame-Setup-" + std::wstring(tag.begin(), tag.end()) + L".exe", wdl(dl.begin(), dl.end());
    if (FAILED(URLDownloadToFileW(nullptr, wdl.c_str(), out.c_str(), 0, nullptr))) { logf("update: download failed"); gUpd = 5; return; }
    { std::lock_guard<std::mutex> l(gUpdM); gUpdFile = out; }
    logf("update: %s downloaded", tag.c_str()); gUpd = 4;
}
static bool isInstalled() {
    wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH);
    return lower(p).find(L"\\programs\\phantomframe\\") != std::wstring::npos;
}

// theme: percyweb.space (near-black, chunky borders, hard offset shadows, red accent)
enum : uint32_t { T_BG = 0x0b0b0b, T_SOFT = 0x141414, T_PANEL = 0x181818, T_TEXT = 0xf5f2ee, T_MUTED = 0xb9b3ac,
                  T_LINE = 0x2a2a2a, T_ACC = 0xd9232e, T_ACCD = 0xb71822 };
static IDWriteFactory* gDW; static ID2D1SolidColorBrush* brAcc;
static void hexc(uint32_t c, float a = 1) { col(((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, a); }
static void stroke(D2D1_RECT_F r, float rad, float w) { D2D1_ROUNDED_RECT q = {r, rad, rad}; dc->DrawRoundedRectangle(&q, br, w, nullptr); }
static void chunk(D2D1_RECT_F r, float rad, uint32_t fill, float sh, uint32_t shc, float a = 1) {
    if (sh > 0) { hexc(shc, a); rrect({r.left + sh, r.top + sh, r.right + sh, r.bottom + sh}, rad); }
    hexc(fill, a); rrect(r, rad); hexc(T_LINE, a); stroke(r, rad, 2);
}
// text whose last character (the brand's trailing period) is drawn in the accent colour
static void txtDot(const wchar_t* s, IDWriteTextFormat* f, D2D1_RECT_F r) {
    IDWriteTextLayout* l; UINT32 n = (UINT32)wcslen(s);
    if (FAILED(gDW->CreateTextLayout(s, n, f, r.right - r.left, r.bottom - r.top, &l))) return;
    l->SetDrawingEffect(brAcc, DWRITE_TEXT_RANGE{n - 1, 1});
    dc->DrawTextLayout(D2D1_POINT_2F{r.left, r.top}, l, br, D2D1_DRAW_TEXT_OPTIONS_NONE); l->Release();
}
static D2D1_MATRIX_3X2_F mul(const D2D1_MATRIX_3X2_F& a, const D2D1_MATRIX_3X2_F& b) {
    return {a._11 * b._11 + a._12 * b._21, a._11 * b._12 + a._12 * b._22, a._21 * b._11 + a._22 * b._21,
            a._21 * b._12 + a._22 * b._22, a._31 * b._11 + a._32 * b._21 + b._31, a._31 * b._12 + a._32 * b._22 + b._32};
}

static void initUI(IDXGIDevice1* dd) {
    HR(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr, (void**)&d2f), L"Direct2D unavailable");
    ID2D1Device* d2dev; HR(d2f->CreateDevice(dd, &d2dev), L"Direct2D device");
    HR(d2dev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc), L"Direct2D context");
    dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    { D2D1_COLOR_F wc = {1, 1, 1, 1}; dc->CreateSolidColorBrush(&wc, nullptr, &br);
      D2D1_COLOR_F ac = {0xd9 / 255.f, 0x23 / 255.f, 0x2e / 255.f, 1}; dc->CreateSolidColorBrush(&ac, nullptr, &brAcc); }
    HR(dc->CreateEffect(kCLSID_Blur, &blur), L"Blur effect");
    HR(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&gDW), L"DirectWrite");
    auto tf = [&](const wchar_t* fam, float sz, DWRITE_FONT_WEIGHT w, DWRITE_TEXT_ALIGNMENT al) {
        IDWriteTextFormat* f; gDW->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sz, L"en-us", &f);
        f->SetTextAlignment(al); f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); return f;
    };
    const wchar_t *DISP = L"Arial Black", *BODY = L"Bahnschrift", *MARK = L"Ink Free";
    fTitle = tf(DISP, 26, DWRITE_FONT_WEIGHT_BLACK, DWRITE_TEXT_ALIGNMENT_LEADING);
    fCap = tf(DISP, 12, DWRITE_FONT_WEIGHT_BLACK, DWRITE_TEXT_ALIGNMENT_LEADING);
    fCenter = tf(DISP, 13, DWRITE_FONT_WEIGHT_BLACK, DWRITE_TEXT_ALIGNMENT_CENTER);
    fLabel = tf(BODY, 16, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
    fValue = tf(BODY, 15, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING);
    fSmall = tf(BODY, 13, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
    fMark = tf(MARK, 19, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
    fNote = tf(BODY, 12, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
    fNote->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP); fNote->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
}

static void startUpdateCheck() { int s = gUpd; if (s != 1 && s != 3) std::thread(updateThread).detach(); }
static void installUpdate() {
    gUpd = 6;
    std::wstring f; { std::lock_guard<std::mutex> l(gUpdM); f = gUpdFile; }
    if ((INT_PTR)ShellExecuteW(nullptr, L"open", f.c_str(), L"/S /launch", nullptr, SW_SHOWNORMAL) > 32) PostMessageW(gWnd, WM_CLOSE, 0, 0);
    else gUpd = 5;
}


static void makeRTV() {
    SC->GetBuffer(0, IID_PPV_ARGS(&gBB)); D->CreateRenderTargetView(gBB, nullptr, &rtv);
    D3D11_TEXTURE2D_DESC d; gBB->GetDesc(&d); bw = d.Width; bh = d.Height;
    IDXGISurface* su; gBB->QueryInterface(__uuidof(IDXGISurface), (void**)&su);
    D2D1_BITMAP_PROPERTIES1 bp = {{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED}, 96, 96,
                                  D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, nullptr};
    HR(dc->CreateBitmapFromDxgiSurface(su, &bp, &d2Target), L"D2D target"); su->Release();
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.MiscFlags = 0; d.CPUAccessFlags = 0; d.Usage = D3D11_USAGE_DEFAULT;
    HR(D->CreateTexture2D(&d, nullptr, &backCopy), L"backdrop texture");
    backCopy->QueryInterface(__uuidof(IDXGISurface), (void**)&su); bp.bitmapOptions = D2D1_BITMAP_OPTIONS_NONE;
    HR(dc->CreateBitmapFromDxgiSurface(su, &bp, &d2Back), L"D2D backdrop"); su->Release();
    blur->SetInput(0, d2Back, TRUE);
}
static void freeRTV() {
    dc->SetTarget(nullptr); blur->SetInput(0, nullptr, TRUE);
    d2Target->Release(); d2Back->Release(); backCopy->Release(); rtv->Release(); gBB->Release();
}

static void drawUI() {
    double t = now(); float dt = (float)std::min(0.05, t - U.tLast); U.tLast = t;
    std::vector<Ev> ev; { std::lock_guard<std::mutex> l(gEvM); ev.swap(gEvQ); }
    bool down = false, up = false;
    for (auto& e : ev) { U.mx = e.x; U.my = e.y; if (e.t == 1) { down = true; U.down = true; } if (e.t == 2) { up = true; U.down = false; } }
    if (gMenuKey.exchange(false)) setMenu(!U.open);

    const float CW = 340, PW = 20 + CW + 20 + CW + 20, PH = gLS ? 742.f : 682.f;
    float s = std::min({std::max(0.75f, std::min(bh / 900.f, 2.f)), bh * 0.94f / PH, bw * 0.94f / PW});
    bool idle = t - gLastMove.load() > 2.5, updReady = gUpd == 4;
    float hs = 56 * s; D2D1_RECT_F hr = {bw - hs - 28 * s, bh - hs - 28 * s, bw - 28 * s, bh - 28 * s};
    bool overHome = inR(hr, U.mx, U.my);
    float homeT = (!U.open && (!idle || overHome)) ? 1.f : 0.f;
    U.home = approach(U.home, homeT, std::min(1.f, dt * 12));
    gUiHot = U.open || (overHome && U.home > 0.3f);
    if (!U.open && U.home > 0.3f) {
        if (down && overHome) U.active = 99;
        if (up && U.active == 99 && overHome) { setMenu(true); down = up = false; U.active = 0; }
    }
    U.anim = std::max(0.f, std::min(1.f, U.anim + (U.open ? dt : -dt) / 0.24f));
    float a = U.anim, e = U.open ? easeOutBack(a) : a;
    float k = s * (0.94f + 0.06f * e), cx = bw * 0.5f, cy = bh * 0.5f + (1 - e) * 24 * s;
    float ux = (U.mx - cx) / k + PW / 2, uy = (U.my - cy) / k + PH / 2;
    U.busy = U.open || (a > 0 && a < 1) || fabsf(U.home - homeT) > 0.01f;
    if (!(gStats || U.home > 0.01f || a > 0)) { if (up) U.active = 0; return; }
    if (U.open && down && !inR({0, 0, PW, PH}, ux, uy)) setMenu(false);

    D2D1_MATRIX_3X2_F I = {1, 0, 0, 1, 0, 0};
    dc->SetTarget(d2Target); dc->BeginDraw(); dc->SetTransform(&I);
    if (gStats) {
        D2D1_MATRIX_3X2_F m = {s, 0, 0, s, 20 * s, 20 * s}; dc->SetTransform(&m);
        wchar_t b[96]; swprintf(b, 96, L"%.0f → %.0f FPS   ·   %ux%u%ls", gInFps, gOutFps, W, H, gFG && !gLS ? L"   ·   FG" : L"");
        chunk({0, 0, 280, 34}, 10, T_BG, 0, 0, 0.9f); hexc(T_TEXT); txt(b, fSmall, {0, 0, 280, 34});
        dc->SetTransform(&I);
    }
    if (U.home > 0.01f) {   // floating home button: black sticker, red hard shadow
        float A = U.home; bool pr = U.active == 99 && U.down && overHome; float o = pr ? 2 * s : 0;
        D2D1_RECT_F r = {hr.left + o, hr.top + o, hr.right + o, hr.bottom + o};
        hexc(T_ACC, A); rrect({r.left + (4 * s - o), r.top + (4 * s - o), r.right + (4 * s - o), r.bottom + (4 * s - o)}, 14 * s);
        hexc(T_BG, 0.92f * A); rrect(r, 14 * s); hexc(T_LINE, A); stroke(r, 14 * s, 2 * s);
        D2D1_MATRIX_3X2_F m = {s, 0, 0, s, r.left, r.top}; dc->SetTransform(&m);
        hexc(T_TEXT, A); brAcc->SetOpacity(A); txtDot(L"P.", fTitle, {0, 0, 56, 56}); brAcc->SetOpacity(1);
        dc->SetTransform(&I);
        if (updReady) { hexc(T_TEXT, A); circle(r.right - 2 * s, r.top + 2 * s, 8 * s); hexc(T_ACC, A); circle(r.right - 2 * s, r.top + 2 * s, 6 * s); }
    }
    if (a > 0) {            // settings sheet
        hexc(0, 0.55f * a); dc->FillRectangle(D2D1_RECT_F{0, 0, (float)bw, (float)bh}, br);
        D2D1_RECT_F pr = {cx - PW / 2 * k, cy - PH / 2 * k, cx + PW / 2 * k, cy + PH / 2 * k};
        D2D1_LAYER_PARAMETERS1 lp = {{-1e6f, -1e6f, 1e6f, 1e6f}, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, I, a, nullptr, D2D1_LAYER_OPTIONS1_NONE};
        dc->PushLayer(&lp, nullptr);
        D2D1_MATRIX_3X2_F m = {k, 0, 0, k, pr.left, pr.top}; dc->SetTransform(&m);
        hexc(T_ACC); rrect({10, 10, PW + 10, PH + 10}, 22);                 // hard red offset shadow
        hexc(T_PANEL); rrect({0, 0, PW, PH}, 22); hexc(T_LINE); stroke({1.5f, 1.5f, PW - 1.5f, PH - 1.5f}, 21, 3);

        bool live = U.open; int id = 0; float y = 0, X0 = 20;
        auto clickable = [&](D2D1_RECT_F r, bool& p) {
            ++id; bool hit = live && inR(r, ux, uy); if (down && hit) U.active = id;
            p = U.active == id && U.down && hit; return up && U.active == id && hit;
        };
        auto section = [&](const wchar_t* name, float h) {
            hexc(T_MUTED); txtDot(name, fCap, {X0 + 4, y, X0 + CW, y + 30}); y += 30;
            chunk({X0, y, X0 + CW, y + h}, 14, T_SOFT, 4, T_BG);
        };
        auto sep = [&](bool last) { if (!last) { hexc(T_LINE); dc->FillRectangle(D2D1_RECT_F{X0 + 16, y - 1, X0 + CW - 16, y + 1}, br); } };
        auto toggle = [&](const wchar_t* label, std::atomic<bool>& v, int si, bool last) {
            D2D1_RECT_F r = {X0, y, X0 + CW, y + 44}; bool p; if (clickable(r, p)) v = !v;
            if (p) { hexc(T_TEXT, 0.05f); dc->FillRectangle(r, br); }
            hexc(T_TEXT); txt(label, fLabel, {X0 + 16, y, X0 + CW - 80, y + 44});
            float& an = U.sw[si]; an = approach(an, v ? 1.f : 0.f, std::min(1.f, dt * 16));
            float sx = X0 + CW - 16 - 52, sy = y + 7;
            col(0.165f + (0.851f - 0.165f) * an, 0.165f + (0.137f - 0.165f) * an, 0.165f + (0.180f - 0.165f) * an, 1);
            rrect({sx, sy, sx + 52, sy + 30}, 15); hexc(T_BG); stroke({sx, sy, sx + 52, sy + 30}, 15, 2);
            hexc(T_TEXT); circle(sx + 15 + 22 * an, sy + 15, 10);
            y += 44; sep(last);
        };
        auto slider = [&](const wchar_t* label, float& v, float lo, float hi, bool last) {
            D2D1_RECT_F r = {X0, y, X0 + CW, y + 64}; bool p; clickable(r, p);
            float tl = X0 + 18, tr = X0 + CW - 18, ty = y + 45;
            if (U.active == id && U.down && live) v = lo + (hi - lo) * clamp01((ux - tl) / (tr - tl));
            float f = clamp01((v - lo) / (hi - lo)); wchar_t b[16]; swprintf(b, 16, L"%d%%", (int)lroundf(f * 100));
            hexc(T_TEXT); txt(label, fLabel, {X0 + 16, y + 6, X0 + CW - 90, y + 32});
            hexc(T_MUTED); txt(b, fValue, {X0 + CW - 110, y + 6, X0 + CW - 16, y + 32});
            hexc(T_LINE); rrect({tl, ty - 3, tr, ty + 3}, 3); hexc(T_ACC); rrect({tl, ty - 3, tl + (tr - tl) * f, ty + 3}, 3);
            float kx = tl + (tr - tl) * f; hexc(T_ACC); circle(kx, ty, 11); hexc(T_TEXT); circle(kx, ty, 7);
            y += 64; sep(last);
        };
        auto segmented = [&](const wchar_t* label, std::atomic<int>& v, bool last) {
            hexc(T_TEXT); txt(label, fLabel, {X0 + 16, y + 4, X0 + CW - 16, y + 32});
            const wchar_t* opts[4] = {L"30", L"60", L"120", L"MAX"};
            float l = X0 + 16, r = X0 + CW - 16, top = y + 36, bot = y + 66, w4 = (r - l) / 4;
            hexc(T_BG); rrect({l, top, r, bot}, 10); hexc(T_LINE); stroke({l, top, r, bot}, 10, 2);
            float& an = U.sw[7]; an = approach(an, (float)v.load(), std::min(1.f, dt * 16));
            hexc(T_ACC); rrect({l + 3 + an * w4, top + 3, l + (an + 1) * w4 - 3, bot - 3}, 7);
            for (int i = 0; i < 4; i++) {
                D2D1_RECT_F sr = {l + i * w4, top, l + (i + 1) * w4, bot}; bool p; if (clickable(sr, p)) v = i;
                hexc(v == i ? T_TEXT : T_MUTED, p ? 0.6f : 1); txt(opts[i], fCenter, sr);
            }
            y += 76; sep(last);
        };
        auto button = [&](const wchar_t* label, uint32_t c, bool last) {
            D2D1_RECT_F r = {X0, y, X0 + CW, y + 44}; bool p; bool cl = clickable(r, p);
            if (p) { hexc(T_TEXT, 0.05f); dc->FillRectangle(r, br); }
            hexc(c); txt(label, fCenter, r); y += 44; sep(last); return cl;
        };

        // header
        hexc(T_TEXT); txtDot(L"SETTINGS.", fTitle, {24, 16, 400, 52});
        {   // marker sticker line, tilted like the site's hand-written notes
            D2D1_MATRIX_3X2_F rot = {0.9986f, -0.0523f, 0.0523f, 0.9986f, 0, 0}, tr = {1, 0, 0, 1, 26, 50};
            D2D1_MATRIX_3X2_F mm = mul(mul(rot, tr), m); dc->SetTransform(&mm);
            hexc(T_ACC); txt(L"tune it your way!", fMark, {0, 0, 300, 28}); dc->SetTransform(&m);
        }
        {   D2D1_RECT_F r = {PW - 124, 22, PW - 24, 58}; bool p; if (clickable(r, p)) setMenu(false);
            float o = p ? 2.f : 0.f; hexc(T_BG); rrect({r.left + 4, r.top + 4, r.right + 4, r.bottom + 4}, 12);
            hexc(p ? T_ACCD : T_ACC); rrect({r.left + o, r.top + o, r.right + o, r.bottom + o}, 12);
            hexc(T_TEXT); txt(L"DONE", fCenter, {r.left + o, r.top + o, r.right + o, r.bottom + o}); }

        // left column
        y = 84; X0 = 20;
        section(L"VIDEO.", 44 * 6 + 76);
        toggle(L"Frame generation", gFG, 0, false); segmented(L"Output frame rate", gFpsSel, false);
        toggle(L"Protect HUD & minimap", gHud, 5, false); toggle(L"External frame-gen mode", gLS, 6, false);
        toggle(L"Low-latency tearing", gTear, 1, false); toggle(L"Full range RGB", gFullRange, 2, false);
        toggle(L"Show stats", gStats, 3, true);
        if (gLS) {
            wchar_t nb[220];
            swprintf(nb, 220, L"Run your own licensed frame-generation app on this window (title \"PhantomFrame\", class "
                              L"\"PhantomFrame\", handle 0x%llX). PhantomFrame doesn't include or ship one.", (unsigned long long)(UINT_PTR)gWnd);
            hexc(T_MUTED); txt(nb, fNote, {X0 + 4, y + 12, X0 + CW, y + 60}); y += 60;
        }

        // right column
        y = 84; X0 = 20 + CW + 20;
        section(L"VIGNETTE REMOVER.", 44 + 64 * 3);
        toggle(L"Remove vignette", gVig, 4, false);
        slider(L"Strength", gVigStr, 0, 0.8f, false); slider(L"Radius", gVigRad, 0.3f, 1.3f, false); slider(L"Softness", gVigSoft, 0.1f, 1, true);
        y += 20;
        section(L"WINDOW.", 88);
        if (button(gIsFull ? L"EXIT FULL SCREEN" : L"ENTER FULL SCREEN", T_TEXT, false)) PostMessageW(gWnd, WM_APP + 1, 0, 0);
        if (button(L"QUIT PHANTOMFRAME", T_ACC, true)) PostMessageW(gWnd, WM_CLOSE, 0, 0);
        y += 20;
        section(L"UPDATES.", 88);
        toggle(L"Auto-update", gAutoUpd, 8, false);
        {
            int st = gUpd; wchar_t lb[96]; std::wstring tag; { std::lock_guard<std::mutex> l(gUpdM); tag = gUpdTag; }
            uint32_t c = T_TEXT;
            switch (st) {
            case 1: swprintf(lb, 96, L"CHECKING…"); c = T_MUTED; break;
            case 2: swprintf(lb, 96, L"UP TO DATE · %hs", APP_VERSION); c = T_MUTED; break;
            case 3: swprintf(lb, 96, L"DOWNLOADING %ls…", tag.c_str()); c = T_MUTED; break;
            case 4: swprintf(lb, 96, L"RESTART TO UPDATE TO %ls", tag.c_str()); c = T_ACC; break;
            case 5: swprintf(lb, 96, L"UPDATE FAILED · TRY AGAIN"); c = T_ACC; break;
            case 6: swprintf(lb, 96, L"INSTALLING..."); c = T_MUTED; break;
            default: swprintf(lb, 96, L"CHECK FOR UPDATES");
            }
            if (button(lb, c, true)) { if (st == 4) installUpdate(); else startUpdateCheck(); }
        }

        // footer
        hexc(T_MUTED, 0.8f);
        wchar_t ft[160]; swprintf(ft, 160, L"M / HOME  menu   ·   F  frame gen   ·   T  tearing   ·   F11  full screen        PhantomFrame %hs  ·  percyweb.space", APP_VERSION);
        txt(ft, fSmall, {0, PH - 46, PW, PH - 14});
        dc->SetTransform(&I); dc->PopLayer();
    }
    dc->EndDraw();
    if (up) U.active = 0;
}

static void show(ID3D11ShaderResourceView* srv) {
    if (gResize.exchange(false)) {
        RECT r; GetClientRect(gWnd, &r);
        if (r.right > 0 && r.bottom > 0) {
            C->ClearState(); freeRTV(); C->Flush();
            SC->ResizeBuffers(0, r.right, r.bottom, DXGI_FORMAT_UNKNOWN, scFlags); makeRTV();
        }
    }
    C->ClearState();
    float s = std::min(bw / (float)W, bh / (float)H);
    D3D11_VIEWPORT vp = {(bw - W * s) / 2, (bh - H * s) / 2, W * s, H * s, 0, 1};
    float black[4] = {0, 0, 0, 1};
    float vv[12] = {gVig ? 1.f : 0.f, gVigStr, gVigRad, gVigSoft, W / (float)H};
    C->UpdateSubresource(gCBV, 0, nullptr, vv, 0, 0);
    C->ClearRenderTargetView(rtv, black); C->OMSetRenderTargets(1, &rtv, nullptr); C->RSSetViewports(1, &vp);
    C->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    C->VSSetShader(vs, nullptr, 0); C->PSSetShader(ps, nullptr, 0); C->PSSetShaderResources(0, 1, &srv);
    C->PSSetSamplers(0, 1, &gSmp); C->PSSetConstantBuffers(1, 1, &gCBV);
    C->Draw(3, 0);
    ID3D11ShaderResourceView* z = nullptr; C->PSSetShaderResources(0, 1, &z);
    drawUI();
    bool tear = gTear && gTearOK && !gLS;   // loop is paced by WaitForVBlank, so never block here
    SC->Present(0, tear ? DXGI_PRESENT_ALLOW_TEARING : 0);
    outN++;
}

static void renderThread() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    HR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &fl, 1, D3D11_SDK_VERSION, &D, nullptr, &C), L"No D3D11 GPU");
    IDXGIDevice1* dd; D->QueryInterface(__uuidof(IDXGIDevice1), (void**)&dd); dd->SetMaximumFrameLatency(1);
    IDXGIAdapter* ad; dd->GetAdapter(&ad); IDXGIFactory2* fa; ad->GetParent(__uuidof(IDXGIFactory2), (void**)&fa);
    IDXGIFactory5* f5;
    if (SUCCEEDED(fa->QueryInterface(__uuidof(IDXGIFactory5), (void**)&f5))) {
        BOOL t = FALSE; f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &t, sizeof t); gTearOK = t; f5->Release();
    }
    scFlags = gTearOK ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; sd.Scaling = DXGI_SCALING_STRETCH; sd.Flags = scFlags;
    HR(fa->CreateSwapChainForHwnd(D, gWnd, &sd, nullptr, nullptr, &SC), L"CreateSwapChain");
    fa->MakeWindowAssociation(gWnd, DXGI_MWA_NO_ALT_ENTER);
    initUI(dd); makeRTV(); logf("swapchain ok %ux%u tearing=%d", bw, bh, (int)gTearOK);

    ID3D11ComputeShader *csConv = cs("E_CONV"), *csDown = cs("E_DOWN"), *csME = cs("E_ME"), *csMed = cs("E_MED"), *csWarp = cs("E_WARP");
    ID3DBlob* b = compile("E_VS", "vs_5_0"); D->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &vs);
    b = compile("E_PS", "ps_5_0"); D->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &ps);
    D3D11_SAMPLER_DESC smd = {D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
                              D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_NEVER, {0, 0, 0, 0}, 0, D3D11_FLOAT32_MAX};
    logf("shaders ok");
    ID3D11SamplerState* smp; D->CreateSamplerState(&smd, &smp);
    const UINT QW = W / 4, QH = H / 4, GW = (QW - 8) / 4 + 1, GH = (QH - 8) / 4 + 1;
    struct { UINT W, H, GW, GH, FULL; float T; UINT HUD, p1; float hr[4]; } cbd = {W, H, GW, GH, 0, 0, 1, 0, {0.012f, 0.735f, 0.205f, 0.975f}};
    D3D11_BUFFER_DESC bd = {sizeof cbd, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ID3D11Buffer* cb; D->CreateBuffer(&bd, nullptr, &cb); gCB = cb; gSmp = smp;
    D->CreateBuffer(&bd, nullptr, &gCBV);
    C->CSSetConstantBuffers(0, 1, &cb); C->CSSetSamplers(0, 1, &smp); C->PSSetSamplers(0, 1, &smp);

    Tex tY = mk(W, H, DXGI_FORMAT_R8_UNORM, false), tUV = mk(W / 2, H / 2, DXGI_FORMAT_R8G8_UNORM, false);
    Tex rgb[2] = {mk(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, true), mk(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, true)};
    Tex lq[2] = {mk(QW, QH, DXGI_FORMAT_R8_UNORM, true), mk(QW, QH, DXGI_FORMAT_R8_UNORM, true)};
    Tex mv = mk(GW, GH, DXGI_FORMAT_R16G16B16A16_FLOAT, true), mv2 = mk(GW, GH, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    Tex out = mk(W, H, DXGI_FORMAT_R8G8B8A8_UNORM, true);

    std::vector<uint8_t> fb((size_t)W * H * 3 / 2);
    IDXGIOutput* outp = nullptr; SC->GetContainingOutput(&outp);
    // Display-clock pacing: every vblank shows the frame for "now", interpolated between the last two
    // unique game frames A -> B. At 120 Hz a 30 fps game gets 4 evenly spaced frames per game frame.
    int A = 0, B = 1, inN = 0; bool haveA = false, haveB = false;
    double ta = 0, tb = 0, vb = 1 / 60.0, tl = now(), tStat = tl, nextP = 0;
    logf("render loop start");
    while (!gQuit) {
        if (!outp || FAILED(outp->WaitForVBlank())) Sleep(4);
        double tn = now(); vb += (std::min(0.05, std::max(0.004, tn - tl)) - vb) * 0.05; tl = tn;
        {   // autosave: write PhantomFrame.ini whenever a setting changes
            static float last[13] = {-1}; static double changed = 0;
            float cur[13] = {(float)gFG, (float)gTear, (float)gFullRange, (float)gStats, (float)gHud, (float)gLS, (float)gVig,
                             (float)gFpsSel, gVigStr, gVigRad, gVigSoft, (float)gIsFull, (float)gAutoUpd};
            if (memcmp(cur, last, sizeof cur)) { if (last[0] >= 0) changed = tn; memcpy(last, cur, sizeof cur); }
            if (changed > 0 && !U.down && tn - changed > 0.3) { saveIni(); changed = 0; }
        }
        bool fresh = false; double t = 0;
        {
            std::lock_guard<std::mutex> l(S.m);
            if (S.fresh) { S.buf.swap(fb); fresh = true; t = S.t; S.fresh = false; }
            S.dups = 0;
        }
        int fsel = gFpsSel; bool realOnly = gLS || fsel == 0; bool fg = gFG && !realOnly;
        if (fresh && fb.size() == (size_t)W * H * 3 / 2) {
            std::swap(A, B); haveA = haveB; haveB = true; ta = tb; tb = t;   // newest frame overwrites the oldest slot
            C->UpdateSubresource(tY.t, 0, nullptr, fb.data(), W, 0);
            C->UpdateSubresource(tUV.t, 0, nullptr, fb.data() + (size_t)W * H, W, 0);
            cbd.FULL = gFullRange; cbd.HUD = gHud; C->UpdateSubresource(cb, 0, nullptr, &cbd, 0, 0);
            run(csConv, {tY.s, tUV.s}, rgb[B].u, W, H);
            run(csDown, {tY.s}, lq[B].u, QW, QH);
            if (fg && haveA) {
                run(csME, {lq[A].s, lq[B].s, mv2.s}, mv.u, GW, GH);
                run(csMed, {mv.s}, mv2.u, GW, GH);
            }
            inN++;
        }
        if (!haveB) continue;
        if (realOnly && !fresh && (gLS || !U.busy)) continue;   // 30 fps / Lossless Scaling mode: present only real frames
        double target = fsel == 1 ? 60 : fsel == 2 ? 120 : 0, Pd = target > 0 ? std::max(1 / target, vb) : vb;
        if (!realOnly && target > 0) {                  // fixed output rate below the display refresh
            if (tn < nextP - vb * 0.5) continue;
            nextP = nextP < tn - 0.1 ? tn + 1 / target : nextP + 1 / target;
        }
        if (!fg || !haveA) show(rgb[B].s);
        else {
            double I = std::min(0.1, std::max(0.01, tb - ta));
            float T = (float)std::min(1.0, (tn - tb + Pd) / I);
            if (T >= 0.999f) show(rgb[B].s);
            else {
                cbd.T = T; cbd.FULL = gFullRange; cbd.HUD = gHud; C->UpdateSubresource(cb, 0, nullptr, &cbd, 0, 0);
                run(csWarp, {rgb[A].s, rgb[B].s, mv2.s}, out.u, W, H);
                show(out.s);
            }
        }
        if (tn - tStat >= 1.0) {
            gInFps = (float)(inN / (tn - tStat)); gOutFps = (float)(outN / (tn - tStat));
            static int ls = 0; if (ls++ < 8) logf("render/s: in %d out %d  vblank %.2f ms", inN, outN, vb * 1000);
            wchar_t ti[160];
            swprintf(ti, 160, L"PhantomFrame  %ux%u  game %.0f fps -> out %.0f fps  FG:%ls   [M menu]",
                     W, H, gInFps, gOutFps, fg ? L"on" : L"off");
            static bool lastLS = false;
            if (gLS != lastLS) { lastLS = gLS; logf("external frame-gen mode %s, target hwnd=0x%llX", lastLS ? "ON" : "off", (unsigned long long)(UINT_PTR)gWnd); }
            SetWindowTextW(gWnd, gLS ? L"PhantomFrame" : ti); inN = outN = 0; tStat = tn;
        }
    }
}

// ---------------------------------------------------------------- window
static void toggleFullscreen() {
    static WINDOWPLACEMENT wp = {sizeof wp}; static bool fs = false;
    DWORD st = GetWindowLongW(gWnd, GWL_STYLE);
    if (!fs) {
        MONITORINFO mi = {sizeof mi}; GetWindowPlacement(gWnd, &wp);
        GetMonitorInfoW(MonitorFromWindow(gWnd, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongW(gWnd, GWL_STYLE, st & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(gWnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        SetWindowLongW(gWnd, GWL_STYLE, st | WS_OVERLAPPEDWINDOW); SetWindowPlacement(gWnd, &wp);
        SetWindowPos(gWnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    fs = !fs; gIsFull = fs;
}
static void pushEv(int t, LPARAM l) {
    std::lock_guard<std::mutex> g(gEvM); gEvQ.push_back({t, (float)(short)LOWORD(l), (float)(short)HIWORD(l)});
}
static bool hideCursor() { return gIsFull && !gMenuOpen && now() - gLastMove.load() > 2.5; }
static LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_SIZE: gResize = true; return 0;
    case WM_MOUSEMOVE: { static LPARAM lastL = -1; if (l != lastL) { lastL = l; gLastMove = now(); pushEv(0, l); } return 0; }
    case WM_LBUTTONDOWN: SetCapture(h); gLastMove = now(); pushEv(1, l); return 0;
    case WM_LBUTTONUP: ReleaseCapture(); pushEv(2, l); return 0;
    case WM_LBUTTONDBLCLK: if (!gUiHot) toggleFullscreen(); pushEv(1, l); return 0;
    case WM_SETCURSOR: if (LOWORD(l) == HTCLIENT) { SetCursor(hideCursor() ? nullptr : LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW)); return TRUE; } break;
    case WM_TIMER: { POINT p; GetCursorPos(&p); if (WindowFromPoint(p) == h && hideCursor()) SetCursor(nullptr); return 0; }
    case WM_APP + 1: toggleFullscreen(); return 0;
    case WM_SYSKEYDOWN: if (w == VK_RETURN) { toggleFullscreen(); return 0; } break;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) { if (gMenuOpen) gMenuKey = true; else DestroyWindow(h); }
        else if (w == 'M' || w == VK_TAB || w == VK_HOME) gMenuKey = true;
        else if (w == VK_F11) toggleFullscreen();
        else if (w == 'F') gFG = !gFG;
        else if (w == 'T') gTear = !gTear;
        else if (w == 'R') gFullRange = !gFullRange;
        return 0;
    case WM_DESTROY:
        saveIni(); gQuit = true;
        if (gUpd == 4 && gAutoUpd) {   // update downloaded but not applied yet: install silently on the way out
            std::wstring f; { std::lock_guard<std::mutex> g(gUpdM); f = gUpdFile; }
            ShellExecuteW(nullptr, L"open", f.c_str(), L"/S", nullptr, SW_HIDE);
        } PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR, int) {
    QueryPerformanceFrequency(&gQpf);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    timeBeginPeriod(1); SetProcessDPIAware();
    wcscpy(gIni, (appDir() + L"\PhantomFrame.ini").c_str()); loadIni();
    gLastMove = now();
    int argc; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int dev = -1, mode = -1; bool list = false, audio = true; std::wstring aud;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        if (a == L"--list") list = true;
        else if (a == L"--noaudio") audio = false;
        else if (a == L"--dev" && i + 1 < argc) dev = _wtoi(argv[++i]);
        else if (a == L"--mode" && i + 1 < argc) mode = _wtoi(argv[++i]);
        else if (a == L"--audio" && i + 1 < argc) aud = argv[++i];
    }
    if (list) { AttachConsole(ATTACH_PARENT_PROCESS); freopen("CONOUT$", "w", stdout); }
    openCapture(dev, mode, list);
    if (list) { fflush(stdout); return 0; }

    WNDCLASSW wc = {CS_DBLCLKS, wndProc, 0, 0, hi, LoadIconW(nullptr, (LPCWSTR)IDI_APPLICATION),
                    LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW), (HBRUSH)GetStockObject(BLACK_BRUSH), nullptr, L"PhantomFrame"};
    RegisterClassW(&wc);
    RECT r = {0, 0, 1280, 720}; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    gWnd = CreateWindowW(L"PhantomFrame", L"PhantomFrame", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
                         r.right - r.left, r.bottom - r.top, nullptr, nullptr, hi, nullptr);
    SetTimer(gWnd, 1, 500, nullptr);
    if (gAutoUpd && isInstalled()) std::thread([] { Sleep(3000); updateThread(); }).detach();
    { wchar_t b[8]; GetPrivateProfileStringW(L"PhantomFrame", L"fullscreen", L"0", b, 8, gIni); if (_wtoi(b)) toggleFullscreen(); }
    logf("window hwnd=0x%llX class=PhantomFrame", (unsigned long long)(UINT_PTR)gWnd);
    gEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::thread(renderThread).detach();
    std::thread(captureThread).detach();
    if (audio) std::thread(audioThread, aud).detach();
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    gQuit = true;
    ExitProcess(0);
}
