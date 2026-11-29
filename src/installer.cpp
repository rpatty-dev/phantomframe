// PhantomFrame installer: per-user (no admin), embeds PhantomFrame.exe as RCDATA 101.
//   PhantomFrame-Setup.exe [/S] [/launch]      install or update (/S = silent, used by the auto-updater)
//   uninstall.exe --uninstall [/S]              remove (settings in %APPDATA%\PhantomFrame are kept)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <knownfolders.h>
#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <string>
#include <thread>
#include <atomic>
#include <cmath>
#include <cwchar>
#include "version.h"

#define WIDE2(x) L##x
#define WIDE(x) WIDE2(x)
static const wchar_t* kVer = WIDE(PF_VERSION);
static const wchar_t* kUninstKeyReal = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PhantomFrame";
#define kUninstKey (_wgetenv(L"PF_TEST_ROOT") ? L"Software\\PhantomFrameInstallerTest" : kUninstKeyReal)

enum : uint32_t { T_BG = 0x0b0b0b, T_SOFT = 0x141414, T_PANEL = 0x181818, T_TEXT = 0xf5f2ee, T_MUTED = 0xb9b3ac,
                  T_LINE = 0x2a2a2a, T_ACC = 0xd9232e, T_ACCD = 0xb71822 };

// ---------------------------------------------------------------- install logic
// PF_TEST_ROOT (testing only) redirects every folder and the registry key into a sandbox
static const wchar_t* testRoot() { const wchar_t* r = _wgetenv(L"PF_TEST_ROOT"); return r && *r ? r : nullptr; }
static std::wstring known(REFKNOWNFOLDERID id) {
    if (const wchar_t* tr = testRoot())
        return std::wstring(tr) + (id == FOLDERID_Programs ? L"\\StartMenu" : id == FOLDERID_Desktop ? L"\\Desktop" : L"\\LocalAppData");
    PWSTR p = nullptr; std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p); return r;
}
static std::wstring installDir() { return known(FOLDERID_LocalAppData) + L"\\Programs\\PhantomFrame"; }
static std::wstring selfPath() { wchar_t b[MAX_PATH]; GetModuleFileNameW(nullptr, b, MAX_PATH); return b; }

static void closeRunning() {
    for (int i = 0; i < 5; i++) {
        HWND w = FindWindowW(L"PhantomFrame", nullptr); if (!w) return;
        DWORD pid = 0; GetWindowThreadProcessId(w, &pid);
        HANDLE p = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
        PostMessageW(w, WM_CLOSE, 0, 0);
        if (p) { if (WaitForSingleObject(p, 6000) == WAIT_TIMEOUT) TerminateProcess(p, 0); CloseHandle(p); }
        Sleep(200);
    }
}
static bool shortcut(const std::wstring& lnk, const std::wstring& target, const std::wstring& args, const std::wstring& dir) {
    IShellLinkW* sl; if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&sl))) return false;
    sl->SetPath(target.c_str()); sl->SetArguments(args.c_str()); sl->SetWorkingDirectory(dir.c_str());
    sl->SetIconLocation(target.c_str(), 0); sl->SetDescription(L"PhantomFrame");
    IPersistFile* pf; bool ok = false;
    if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, (void**)&pf))) { ok = SUCCEEDED(pf->Save(lnk.c_str(), TRUE)); pf->Release(); }
    sl->Release(); return ok;
}
static bool writePayload(const std::wstring& dst) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(101), MAKEINTRESOURCEW(10)); if (!r) return false;
    HGLOBAL g = LoadResource(nullptr, r); DWORD n = SizeofResource(nullptr, r); const void* d = LockResource(g);
    std::wstring tmp = dst + L".new";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0; BOOL ok = WriteFile(f, d, n, &w, nullptr) && w == n; CloseHandle(f);
    if (!ok) { DeleteFileW(tmp.c_str()); return false; }
    if (MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    std::wstring old = dst + L".old"; DeleteFileW(old.c_str());   // still locked: move it aside, then retry
    return MoveFileExW(dst.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING) && MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
}
static void regStr(HKEY k, const wchar_t* n, const std::wstring& v) { RegSetValueExW(k, n, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * 2)); }
static void regDw(HKEY k, const wchar_t* n, DWORD v) { RegSetValueExW(k, n, 0, REG_DWORD, (const BYTE*)&v, 4); }

static std::atomic<int> gStep{0};   // progress 0..4
static std::wstring gErr;
static bool doInstall(bool desktop) {
    std::wstring dir = installDir(), exe = dir + L"\\PhantomFrame.exe", un = dir + L"\\uninstall.exe";
    gStep = 1; closeRunning();
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    if (testRoot()) { SHCreateDirectoryExW(nullptr, known(FOLDERID_Programs).c_str(), nullptr); SHCreateDirectoryExW(nullptr, known(FOLDERID_Desktop).c_str(), nullptr); }
    DeleteFileW((exe + L".old").c_str());
    gStep = 2;
    if (!writePayload(exe)) { gErr = L"Couldn't write PhantomFrame.exe. Close PhantomFrame and try again."; return false; }
    if (_wcsicmp(selfPath().c_str(), un.c_str())) CopyFileW(selfPath().c_str(), un.c_str(), FALSE);
    gStep = 3;
    shortcut(known(FOLDERID_Programs) + L"\\PhantomFrame.lnk", exe, L"", dir);
    if (desktop) shortcut(known(FOLDERID_Desktop) + L"\\PhantomFrame.lnk", exe, L"", dir);
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstKey, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        regStr(k, L"DisplayName", L"PhantomFrame"); regStr(k, L"DisplayVersion", kVer); regStr(k, L"Publisher", L"rpatty-dev");
        regStr(k, L"DisplayIcon", exe); regStr(k, L"InstallLocation", dir); regStr(k, L"URLInfoAbout", L"https://github.com/rpatty-dev/phantomframe");
        regStr(k, L"UninstallString", L"\"" + un + L"\" --uninstall"); regStr(k, L"QuietUninstallString", L"\"" + un + L"\" --uninstall /S");
        regDw(k, L"NoModify", 1); regDw(k, L"NoRepair", 1);
        WIN32_FILE_ATTRIBUTE_DATA fa; if (GetFileAttributesExW(exe.c_str(), GetFileExInfoStandard, &fa)) regDw(k, L"EstimatedSize", fa.nFileSizeLow / 1024 + 64);
        RegCloseKey(k);
    }
    gStep = 4; return true;
}
static bool doUninstall() {
    std::wstring dir = installDir();
    gStep = 1; closeRunning();
    gStep = 2;
    DeleteFileW((dir + L"\\PhantomFrame.exe").c_str()); DeleteFileW((dir + L"\\PhantomFrame.exe.old").c_str());
    DeleteFileW((known(FOLDERID_Programs) + L"\\PhantomFrame.lnk").c_str());
    DeleteFileW((known(FOLDERID_Desktop) + L"\\PhantomFrame.lnk").c_str());
    gStep = 3; RegDeleteTreeW(HKEY_CURRENT_USER, kUninstKey);
    // this exe is uninstall.exe inside the folder: delete it (and the folder) once we've exited
    std::wstring cmd = L"cmd.exe /c ping 127.0.0.1 -n 3 >nul & del /f /q \"" + dir + L"\\uninstall.exe\" & rmdir \"" + dir + L"\"";
    STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi;
    if (CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    gStep = 4; return true;
}
static void launchApp() {
    std::wstring dir = installDir(), exe = dir + L"\\PhantomFrame.exe";
    ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL);
}

// ---------------------------------------------------------------- UI
static const float WW = 600, WH = 430;
static HWND gWnd; static float gSc = 1;
static ID2D1Factory* gF; static ID2D1HwndRenderTarget* rt; static ID2D1SolidColorBrush *br, *brAcc;
static IDWriteFactory* gDW; static IDWriteTextFormat *fBrand, *fHuge, *fBtn, *fBody, *fSmall, *fMark, *fChip, *fTick;
static bool gUninstall = false, optDesk = true, optLaunch = true;
enum { S_WELCOME, S_WORK, S_DONE, S_ERR } ;
static std::atomic<int> gState{S_WELCOME};
static float mx = -1, my = -1, gBar = 0; static int pressed = 0; static double t0;

static double secs() { static LARGE_INTEGER f = {}; if (!f.QuadPart) QueryPerformanceFrequency(&f); LARGE_INTEGER c; QueryPerformanceCounter(&c); return (double)c.QuadPart / f.QuadPart; }
static void hexc(uint32_t c, float a = 1) { D2D1_COLOR_F k = {((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, a}; br->SetColor(&k); }
static void rr(D2D1_RECT_F r, float rad) { D2D1_ROUNDED_RECT q = {r, rad, rad}; rt->FillRoundedRectangle(&q, br); }
static void rs(D2D1_RECT_F r, float rad, float w) { D2D1_ROUNDED_RECT q = {r, rad, rad}; rt->DrawRoundedRectangle(&q, br, w, nullptr); }
static void tx(const wchar_t* s, IDWriteTextFormat* f, D2D1_RECT_F r) { rt->DrawText(s, (UINT32)wcslen(s), f, &r, br, D2D1_DRAW_TEXT_OPTIONS_NONE, DWRITE_MEASURING_MODE_NATURAL); }
static void txDot(const wchar_t* s, IDWriteTextFormat* f, D2D1_RECT_F r) {
    IDWriteTextLayout* l; UINT32 n = (UINT32)wcslen(s);
    if (FAILED(gDW->CreateTextLayout(s, n, f, r.right - r.left, r.bottom - r.top, &l))) return;
    l->SetDrawingEffect(brAcc, DWRITE_TEXT_RANGE{n - 1, 1}); rt->DrawTextLayout(D2D1_POINT_2F{r.left, r.top}, l, br, D2D1_DRAW_TEXT_OPTIONS_NONE); l->Release();
}
static bool in(D2D1_RECT_F r) { return mx >= r.left && mx < r.right && my >= r.top && my < r.bottom; }
static D2D1_MATRIX_3X2_F rotAt(float deg, float x, float y) {
    float a = deg * 3.14159265f / 180, c = cosf(a), s = sinf(a);
    return {c, s, -s, c, x - c * x + s * y, y - s * x - c * y};
}
static IDWriteTextFormat* tf(const wchar_t* fam, float sz, DWRITE_FONT_WEIGHT w, DWRITE_TEXT_ALIGNMENT al, bool center = true) {
    IDWriteTextFormat* f; gDW->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sz, L"en-us", &f);
    f->SetTextAlignment(al); f->SetParagraphAlignment(center ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); return f;
}

// layout rects
static const D2D1_RECT_F rClose = {WW - 52, 14, WW - 16, 50};
static const D2D1_RECT_F rDesk = {28, 262, 270, 290}, rLaunch = {290, 262, 560, 290};
static const D2D1_RECT_F rMain = {28, 330, WW - 28, 378};
static const D2D1_RECT_F rLeft = {28, 330, 400, 378}, rRight = {416, 330, WW - 28, 378};

static void bigButton(D2D1_RECT_F r, const wchar_t* label, uint32_t fill, uint32_t shadow, uint32_t text, int id) {
    bool hov = in(r), pr = pressed == id && hov; float o = pr ? 4.f : hov ? 2.f : 0.f;
    hexc(shadow); rr({r.left + 5, r.top + 5, r.right + 5, r.bottom + 5}, 14);
    hexc(fill); rr({r.left + o, r.top + o, r.right + o, r.bottom + o}, 14);
    hexc(T_BG); rs({r.left + o, r.top + o, r.right + o, r.bottom + o}, 14, 2);
    hexc(text); tx(label, fBtn, {r.left + o, r.top + o, r.right + o, r.bottom + o});
}
static void checkbox(D2D1_RECT_F r, const wchar_t* label, bool v) {
    D2D1_RECT_F b = {r.left, r.top + 3, r.left + 22, r.top + 25};
    hexc(v ? T_ACC : T_SOFT); rr(b, 6); hexc(in(r) ? T_MUTED : T_LINE); rs(b, 6, 2.5f);
    if (v) { hexc(T_TEXT); rt->DrawLine({b.left + 5, b.top + 11}, {b.left + 9.5f, b.top + 16}, br, 3); rt->DrawLine({b.left + 9.5f, b.top + 16}, {b.left + 17, b.top + 6}, br, 3); }
    hexc(T_TEXT); tx(label, fBody, {r.left + 34, r.top, r.right, r.bottom});
}

static void paint() {
    rt->BeginDraw(); D2D1_MATRIX_3X2_F I = {1, 0, 0, 1, 0, 0}; rt->SetTransform(&I);
    double t = secs() - t0;
    hexc(T_BG); rt->FillRectangle(D2D1_RECT_F{0, 0, WW, WH}, br);
    int st = gState;

    // brand row + close
    hexc(T_TEXT); txDot(L"RPATTY.", fBrand, {28, 18, 220, 50});
    hexc(T_MUTED); tx(gUninstall ? L"/  UNINSTALLER" : L"/  INSTALLER", fSmall, {132, 18, 320, 50});
    hexc(in(rClose) ? T_ACC : T_SOFT); rr(rClose, 10); hexc(T_LINE); rs(rClose, 10, 2);
    hexc(T_TEXT); rt->DrawLine({rClose.left + 12, rClose.top + 12}, {rClose.right - 12, rClose.bottom - 12}, br, 2.5f);
    rt->DrawLine({rClose.right - 12, rClose.top + 12}, {rClose.left + 12, rClose.bottom - 12}, br, 2.5f);

    // title
    float slide = (float)std::max(0.0, 1 - t / 0.45); slide = slide * slide * 24;
    hexc(T_TEXT); tx(L"PHANTOM", fHuge, {26 - slide, 64, 520, 128}); txDot(L"FRAME.", fHuge, {26 - slide * 0.6f, 118, 520, 182});
    // marker note
    D2D1_MATRIX_3X2_F m = rotAt(-3, 40, 205); rt->SetTransform(&m);
    hexc(T_ACC);
    const wchar_t* note = gUninstall ? (st == S_DONE ? L"see you around!" : L"sad to see you go!") : st == S_DONE ? L"all set, have fun!" : L"smooth frames, zero fuss!";
    tx(note, fMark, {32, 188, 420, 224}); rt->SetTransform(&I);

    // sticker badge
    { float bob = sinf((float)t * 2.2f) * 2.5f; D2D1_MATRIX_3X2_F r = rotAt(9, 486, 150 + bob); rt->SetTransform(&r);
      D2D1_ELLIPSE e = {{486, 150 + bob}, 60, 60};
      hexc(T_TEXT); D2D1_ELLIPSE es = {{490, 154 + bob}, 60, 60}; rt->FillEllipse(&es, br);
      hexc(T_ACC); rt->FillEllipse(&e, br); hexc(T_BG); rt->DrawEllipse(&e, br, 3);
      hexc(T_TEXT); tx(L"UP TO", fChip, {426, 106 + bob, 546, 128 + bob}); tx(L"120", fBtn, {426, 124 + bob, 546, 162 + bob});
      tx(L"FPS", fChip, {426, 160 + bob, 546, 184 + bob});
      rt->SetTransform(&I); }

    // version chip
    { D2D1_RECT_F c = {28, 232, 108, 254}; hexc(T_SOFT); rr(c, 11); hexc(T_LINE); rs(c, 11, 2); hexc(T_TEXT); tx(kVer, fChip, c); }

    if (!gUninstall && (st == S_WELCOME || st == S_ERR)) {
        checkbox(rDesk, L"Desktop shortcut", optDesk); checkbox(rLaunch, L"Launch when done", optLaunch);
    }
    hexc(T_MUTED);
    std::wstring sub = st == S_ERR ? gErr
        : gUninstall ? L"Removes the app and shortcuts. Your settings in %APPDATA%\\PhantomFrame are kept."
                     : L"Installs to %LOCALAPPDATA%\\Programs\\PhantomFrame  \u00b7  no admin needed  \u00b7  updates itself";
    if (st == S_ERR) hexc(T_ACC);
    tx(sub.c_str(), fSmall, {28, 296, WW - 28, 320});

    // primary action / progress
    if (st == S_WORK) {
        float target = gStep / 4.f; gBar += (target - gBar) * 0.18f;
        hexc(T_SOFT); rr(rMain, 14); hexc(T_ACC);
        if (gBar > 0.01f) rr({rMain.left, rMain.top, rMain.left + (rMain.right - rMain.left) * gBar, rMain.bottom}, 14);
        hexc(T_LINE); rs(rMain, 14, 2);
        static const wchar_t* steps[] = {L"STARTING\u2026", L"CLOSING PHANTOMFRAME\u2026", L"COPYING FILES\u2026", L"ADDING SHORTCUTS\u2026", L"FINISHING\u2026"};
        static const wchar_t* usteps[] = {L"STARTING\u2026", L"CLOSING PHANTOMFRAME\u2026", L"REMOVING FILES\u2026", L"CLEANING UP\u2026", L"FINISHING\u2026"};
        hexc(T_TEXT); tx((gUninstall ? usteps : steps)[std::min(4, (int)gStep)], fBtn, rMain);
    } else if (st == S_DONE) {
        if (gUninstall) bigButton(rMain, L"CLOSE", T_ACC, T_TEXT, T_TEXT, 3);
        else { bigButton(rLeft, L"LAUNCH", T_ACC, T_TEXT, T_TEXT, 1); bigButton(rRight, L"CLOSE", T_PANEL, T_ACC, T_TEXT, 3); }
    } else {
        bigButton(rMain, gUninstall ? L"UNINSTALL" : st == S_ERR ? L"TRY AGAIN" : L"INSTALL", T_ACC, T_TEXT, T_TEXT, 1);
    }

    // ticker strip
    D2D1_RECT_F strip = {0, WH - 34, WW, WH};
    hexc(T_ACC); rt->FillRectangle(strip, br);
    rt->PushAxisAlignedClip(strip, D2D1_ANTIALIAS_MODE_ALIASED);
    const wchar_t* tick = L"LOW LATENCY  /  FRAME GEN  /  VIGNETTE REMOVER  /  HUD PROTECT  /  AUTO-UPDATES  /  ";
    float tw = 640, off = -fmodf((float)t * 40, tw);
    hexc(T_BG); for (int i = 0; i < 3; i++) tx(tick, fTick, {off + i * tw, WH - 34, off + (i + 1) * tw, WH});
    rt->PopAxisAlignedClip();
    hexc(T_LINE); rt->DrawRectangle(D2D1_RECT_F{1.5f, 1.5f, WW - 1.5f, WH - 1.5f}, br, 3);
    if (rt->EndDraw() == D2DERR_RECREATE_TARGET) { rt->Release(); rt = nullptr; }
}

static void ensureTarget() {
    if (rt) return;
    RECT rc; GetClientRect(gWnd, &rc);
    D2D1_RENDER_TARGET_PROPERTIES p = {D2D1_RENDER_TARGET_TYPE_DEFAULT, {DXGI_FORMAT_UNKNOWN, D2D1_ALPHA_MODE_UNKNOWN}, 96 * gSc, 96 * gSc,
                                       D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT};
    D2D1_HWND_RENDER_TARGET_PROPERTIES hp = {gWnd, {(UINT32)rc.right, (UINT32)rc.bottom}, D2D1_PRESENT_OPTIONS_NONE};
    gF->CreateHwndRenderTarget(&p, &hp, &rt);
    D2D1_COLOR_F w = {1, 1, 1, 1}, a = {0xd9 / 255.f, 0x23 / 255.f, 0x2e / 255.f, 1};
    if (br) br->Release(); if (brAcc) brAcc->Release();
    rt->CreateSolidColorBrush(&w, nullptr, &br); rt->CreateSolidColorBrush(&a, nullptr, &brAcc);
}

static void startWork() {
    gState = S_WORK; gStep = 0; gBar = 0;
    std::thread([] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        Sleep(250);
        bool ok = gUninstall ? doUninstall() : doInstall(optDesk);
        Sleep(400);
        gState = ok ? S_DONE : S_ERR;
        if (ok && !gUninstall && optLaunch) { Sleep(500); launchApp(); PostMessageW(gWnd, WM_CLOSE, 0, 0); }
    }).detach();
}
static void click(int id) {
    int st = gState;
    if (id == 9) { if (st != S_WORK) DestroyWindow(gWnd); return; }
    if (st == S_WELCOME || st == S_ERR) {
        if (id == 4) optDesk = !optDesk; else if (id == 5) optLaunch = !optLaunch; else if (id == 1) startWork();
    } else if (st == S_DONE) {
        if (id == 1) { launchApp(); DestroyWindow(gWnd); } else if (id == 3) DestroyWindow(gWnd);
    }
}
static int hit() {
    int st = gState;
    if (in(rClose)) return 9;
    if (st == S_WELCOME || st == S_ERR) {
        if (!gUninstall && in(rDesk)) return 4; if (!gUninstall && in(rLaunch)) return 5; if (in(rMain)) return 1;
    } else if (st == S_DONE) {
        if (gUninstall) { if (in(rMain)) return 3; } else { if (in(rLeft)) return 1; if (in(rRight)) return 3; }
    }
    return 0;
}

static LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); ensureTarget(); if (rt) paint(); EndPaint(h, &ps); return 0; }
    case WM_TIMER: InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEMOVE: { mx = (short)LOWORD(l) / gSc; my = (short)HIWORD(l) / gSc;
        TRACKMOUSEEVENT te = {sizeof te, TME_LEAVE, h, 0}; TrackMouseEvent(&te);
        SetCursor(LoadCursorW(nullptr, (LPCWSTR)(hit() ? IDC_HAND : IDC_ARROW))); return 0; }
    case WM_MOUSELEAVE: mx = my = -1; return 0;
    case WM_SETCURSOR: if (LOWORD(l) == HTCLIENT) return TRUE; break;
    case WM_LBUTTONDOWN: {
        mx = (short)LOWORD(l) / gSc; my = (short)HIWORD(l) / gSc;
        pressed = hit();
        if (!pressed) { ReleaseCapture(); SendMessageW(h, WM_NCLBUTTONDOWN, HTCAPTION, 0); }   // drag window
        else SetCapture(h);
        return 0; }
    case WM_LBUTTONUP: { ReleaseCapture(); int p = pressed; pressed = 0; if (p && p == hit()) click(p); return 0; }
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) click(9);
        else if (w == VK_RETURN) { int st = gState; click(st == S_DONE && gUninstall ? 3 : 1); }
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int argc; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool silent = false, launch = false;
    for (int i = 1; i < argc; i++) {
        if (!_wcsicmp(argv[i], L"/S") || !_wcsicmp(argv[i], L"--silent")) silent = true;
        else if (!_wcsicmp(argv[i], L"/launch") || !_wcsicmp(argv[i], L"--launch")) launch = true;
        else if (!_wcsicmp(argv[i], L"--uninstall") || !_wcsicmp(argv[i], L"/uninstall")) gUninstall = true;
    }
    if (silent) {
        bool ok;
        if (gUninstall) ok = doUninstall();
        else { // keep an existing desktop shortcut on silent updates, never add one
            std::wstring d = known(FOLDERID_Desktop) + L"\\PhantomFrame.lnk";
            ok = doInstall(GetFileAttributesW(d.c_str()) != INVALID_FILE_ATTRIBUTES);
            if (ok && launch) launchApp();
        }
        return ok ? 0 : 1;
    }

    SetProcessDPIAware();
    HDC sdc = GetDC(nullptr); gSc = GetDeviceCaps(sdc, LOGPIXELSX) / 96.f; ReleaseDC(nullptr, sdc);
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, (void**)&gF);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&gDW);
    const wchar_t *DISP = L"Arial Black", *BODY = L"Bahnschrift";
    fBrand = tf(DISP, 18, DWRITE_FONT_WEIGHT_BLACK, DWRITE_TEXT_ALIGNMENT_LEADING);
    fHuge = tf(DISP, 54, DWRITE_FONT_WEIGHT_BLACK, DWRITE_TEXT_ALIGNMENT_LEADING);
    fBtn = tf(DISP, 18, DWRITE_FONT_WEIGHT_BLACK, DWRITE_TEXT_ALIGNMENT_CENTER);
    fChip = tf(DISP, 12, DWRITE_FONT_WEIGHT_BLACK, DWRITE_TEXT_ALIGNMENT_CENTER);
    fTick = tf(DISP, 12, DWRITE_FONT_WEIGHT_BLACK, DWRITE_TEXT_ALIGNMENT_LEADING);
    fBody = tf(BODY, 16, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
    fSmall = tf(BODY, 13, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
    fMark = tf(L"Ink Free", 26, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);

    WNDCLASSW wc = {CS_DROPSHADOW, wndProc, 0, 0, hi, LoadIconW(hi, MAKEINTRESOURCEW(1)), LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW),
                    nullptr, nullptr, L"PhantomFrameSetup"};
    RegisterClassW(&wc);
    int w = (int)(WW * gSc), h = (int)(WH * gSc);
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    gWnd = CreateWindowExW(WS_EX_APPWINDOW, L"PhantomFrameSetup", gUninstall ? L"Uninstall PhantomFrame" : L"PhantomFrame Setup",
                           WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX, wa.left + (wa.right - wa.left - w) / 2, wa.top + (wa.bottom - wa.top - h) / 2,
                           w, h, nullptr, nullptr, hi, nullptr);
    DWORD corner = 3; DwmSetWindowAttribute(gWnd, 33, &corner, sizeof corner);   // small rounded corners (Win11)
    BOOL dark = TRUE; DwmSetWindowAttribute(gWnd, 20, &dark, sizeof dark);
    t0 = secs();
    ShowWindow(gWnd, SW_SHOW); SetTimer(gWnd, 1, 15, nullptr);
    MSG msg; while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return 0;
}
