// ==WindhawkMod==
// @id              capture-shield
// @name            Capture Shield
// @description     Adds "Screenshot" and "Hide from screen capture" to every window's title bar menu
// @version         1.2
// @author          lowell
// @include         *
// @exclude         windhawk.exe
// @exclude         dwm.exe
// @exclude         csrss.exe
// @exclude         winlogon.exe
// @exclude         LogonUI.exe
// @exclude         SearchHost.exe
// @exclude         SearchApp.exe
// @exclude         StartMenuExperienceHost.exe
// @exclude         ShellExperienceHost.exe
// @exclude         msedgewebview2.exe
// @compilerOptions -luser32 -lgdi32 -ldwmapi -lole32 -lshell32 -lwindowscodecs -luuid
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Capture Shield

Right-click any window's title bar (or Alt+Space, or Shift+right-click its
taskbar button). Two new items appear above **Close**:

**Screenshot** takes a picture of just that window, without the desktop or
the windows around it. The image goes to the clipboard and is saved as PNG
to `Pictures\Screenshots`.

**Hide from screen capture** keeps the window visible to you, while
screenshots, Snipping Tool, OBS, Discord / Teams / browser screen sharing and
screen recorders don't see it. In a full-screen capture whatever is behind the
window shows through; in a window capture it comes out black.

Hiding uses `SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE)` (Windows 10
2004+). The flag lives on the window: closing and reopening the window clears
it.

**Always hidden windows** (Settings tab) is the permanent list: add a row
with an exe name (`discord.exe`), a piece of the window title (`Bitwarden`),
or both (`chrome.exe` + `Gmail`). Matching windows are hidden the moment they
open, and also when their title changes to match (browser tabs). Removing a
row makes those windows capturable again. A tick or untick you make from the
title bar menu always wins over the list for that window.

Notes:
- Apps that draw their own title bar (Discord, some Electron apps) may not
  show a menu on title bar right-click. Use Alt+Space or Shift+right-click on
  the taskbar button instead.
- Disabling the mod makes all windows it hid capturable again.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- menuText: Hide from screen capture
  $name: Hide item text
- screenshotText: Screenshot
  $name: Screenshot item text
- screenshotToClipboard: true
  $name: Copy screenshot to clipboard
- screenshotToFile: true
  $name: Save screenshot as PNG
- screenshotFolder: ""
  $name: Screenshot folder
  $description: Empty means Pictures\Screenshots
- hiddenWindows:
  - - process: ""
      $name: Process (exe)
      $description: e.g. discord.exe. Wildcards * and ? work. Empty = any app
    - title: ""
      $name: Window title contains
      $description: e.g. Bitwarden. Not case-sensitive. With * or ? it must match the whole title. Empty = every window of that app
  $name: Always hidden windows
  $description: Windows matching a row are hidden from capture as soon as they open (or when their title starts matching). Fill at least one field per row
*/
// ==/WindhawkModSettings==

#include <windows.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <wincodec.h>
#include <string>
#include <vector>
#include <cwctype>
#include <algorithm>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

// System command IDs must be < 0xF000 and have the low 4 bits clear.
constexpr UINT kCmdToggle = 0xE5A0;
constexpr UINT kCmdSeparator = 0xE5B0;  // marker id for our separator (not clickable)
constexpr UINT kCmdScreenshot = 0xE5C0;
constexpr WCHAR kPropHidden[] = L"CaptureShield.Hidden";

// Values of kPropHidden on a window.
enum Mark : UINT_PTR {
    kNoMark = 0,
    kManualHidden = 1,   // ticked from the menu
    kRuleHidden = 2,     // hidden by a settings row
    kManualVisible = 3,  // unticked from the menu: rules leave it alone
};

struct {
    std::wstring hideText;
    std::wstring shotText;
    std::wstring shotFolder;
    bool shotToClipboard = true;
    bool shotToFile = true;
    // Title patterns of rows whose process matches this process (lower case).
    // An empty pattern means every window of this process.
    std::vector<std::wstring> titleRules;
} g_settings;

static std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

static bool HasWildcard(const std::wstring& s) {
    return s.find_first_of(L"*?") != std::wstring::npos;
}

// Whole-string match with * and ?; both sides already lower case.
static bool Glob(const wchar_t* p, const wchar_t* s) {
    const wchar_t *star = nullptr, *mark = nullptr;
    while (*s) {
        if (*p == L'*') { star = p++; mark = s; }
        else if (*p == L'?' || *p == *s) { p++; s++; }
        else if (star) { p = star + 1; s = ++mark; }
        else return false;
    }
    while (*p == L'*') p++;
    return !*p;
}

// ---------------------------------------------------------------------------
// Hide from capture

static bool IsTopLevelCandidate(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    if (GetAncestor(hwnd, GA_ROOT) != hwnd) return false;
    LONG style = GetWindowLongW(hwnd, GWL_STYLE);
    return (style & WS_CHILD) == 0;
}

static bool IsHidden(HWND hwnd) {
    DWORD aff = WDA_NONE;
    return GetWindowDisplayAffinity(hwnd, &aff) && aff != WDA_NONE;
}

static Mark GetMark(HWND hwnd) {
    return (Mark)(UINT_PTR)GetPropW(hwnd, kPropHidden);
}

static void SetMark(HWND hwnd, Mark mark) {
    if (mark == kNoMark) RemovePropW(hwnd, kPropHidden);
    else SetPropW(hwnd, kPropHidden, (HANDLE)(UINT_PTR)mark);
}

static bool SetHidden(HWND hwnd, bool hide, Mark mark) {
    if (!SetWindowDisplayAffinity(hwnd, hide ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE)) {
        Wh_Log(L"SetWindowDisplayAffinity(%p, %d) failed: %u", hwnd, hide, GetLastError());
        return false;
    }
    SetMark(hwnd, mark);
    Wh_Log(L"%p -> %s", hwnd, hide ? L"hidden" : L"visible");
    return true;
}

static bool MatchesRule(HWND hwnd) {
    if (g_settings.titleRules.empty()) return false;
    WCHAR buf[512] = L"";
    GetWindowTextW(hwnd, buf, ARRAYSIZE(buf));
    std::wstring title = Lower(buf);
    for (const auto& rule : g_settings.titleRules) {
        if (rule.empty()) return true;
        if (HasWildcard(rule) ? Glob(rule.c_str(), title.c_str())
                              : title.find(rule) != std::wstring::npos) {
            return true;
        }
    }
    return false;
}

// Hide or unhide a window according to the settings list.
static void ApplyRules(HWND hwnd) {
    if (!IsTopLevelCandidate(hwnd)) return;
    Mark mark = GetMark(hwnd);
    if (mark == kManualHidden || mark == kManualVisible) return;  // the menu wins

    bool match = MatchesRule(hwnd);
    if (match && !IsHidden(hwnd)) {
        SetHidden(hwnd, true, kRuleHidden);
    } else if (!match && mark == kRuleHidden) {
        SetHidden(hwnd, false, kNoMark);
    }
}

static void ToggleFromMenu(HWND hwnd) {
    if (IsHidden(hwnd)) {
        // Remember the untick so a matching row doesn't hide it again.
        SetHidden(hwnd, false, MatchesRule(hwnd) ? kManualVisible : kNoMark);
    } else {
        SetHidden(hwnd, true, kManualHidden);
    }
}

// ---------------------------------------------------------------------------
// Screenshot of one window

static bool SavePng(HBITMAP bmp, const std::wstring& path) {
    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = false;

    IWICImagingFactory* factory = nullptr;
    IWICBitmap* wicBmp = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;

    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&factory)))) break;
        if (FAILED(factory->CreateBitmapFromHBITMAP(bmp, nullptr, WICBitmapIgnoreAlpha, &wicBmp))) break;
        if (FAILED(factory->CreateStream(&stream))) break;
        if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) break;
        if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))) break;
        if (FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) break;
        if (FAILED(encoder->CreateNewFrame(&frame, nullptr))) break;
        if (FAILED(frame->Initialize(nullptr))) break;
        UINT w, h;
        wicBmp->GetSize(&w, &h);
        if (FAILED(frame->SetSize(w, h))) break;
        WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
        if (FAILED(frame->SetPixelFormat(&fmt))) break;
        if (FAILED(frame->WriteSource(wicBmp, nullptr))) break;
        if (FAILED(frame->Commit())) break;
        if (FAILED(encoder->Commit())) break;
        ok = true;
    } while (false);

    if (frame) frame->Release();
    if (encoder) encoder->Release();
    if (stream) stream->Release();
    if (wicBmp) wicBmp->Release();
    if (factory) factory->Release();
    if (SUCCEEDED(hrInit)) CoUninitialize();
    return ok;
}

static bool CopyToClipboard(HWND owner, HBITMAP bmp) {
    BITMAP bm;
    if (!GetObjectW(bmp, sizeof(bm), &bm)) return false;

    BITMAPINFOHEADER bih{.biSize = sizeof(bih), .biWidth = bm.bmWidth, .biHeight = bm.bmHeight,
                         .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB};
    DWORD dataSize = (DWORD)bm.bmWidth * 4 * (DWORD)bm.bmHeight;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(bih) + dataSize);
    if (!mem) return false;

    BYTE* p = (BYTE*)GlobalLock(mem);
    memcpy(p, &bih, sizeof(bih));
    HDC dc = GetDC(nullptr);
    int lines = GetDIBits(dc, bmp, 0, bm.bmHeight, p + sizeof(bih), (BITMAPINFO*)p, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    // Opaque alpha so apps that honor it don't show a transparent image.
    for (DWORD i = 3; i < dataSize; i += 4) p[sizeof(bih) + i] = 0xFF;
    GlobalUnlock(mem);

    if (!lines || !OpenClipboard(owner)) {
        GlobalFree(mem);
        return false;
    }
    EmptyClipboard();
    bool ok = SetClipboardData(CF_DIB, mem) != nullptr;
    CloseClipboard();
    if (!ok) GlobalFree(mem);
    return ok;
}

static std::wstring ScreenshotPath(HWND hwnd) {
    std::wstring folder = g_settings.shotFolder;
    if (folder.empty()) {
        PWSTR known = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Screenshots, KF_FLAG_CREATE, nullptr, &known))) {
            folder = known;
        }
        CoTaskMemFree(known);
    }
    if (folder.empty()) return L"";
    SHCreateDirectoryExW(nullptr, folder.c_str(), nullptr);

    WCHAR title[80] = L"";
    GetWindowTextW(hwnd, title, ARRAYSIZE(title));
    std::wstring name;
    for (WCHAR* c = title; *c; c++) {
        name += wcschr(L"\\/:*?\"<>|", *c) || *c < 32 ? L'_' : *c;
    }
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.pop_back();
    if (name.empty()) name = L"Window";

    SYSTEMTIME st;
    GetLocalTime(&st);
    WCHAR stamp[64];
    swprintf_s(stamp, L" %04d-%02d-%02d %02d-%02d-%02d", st.wYear, st.wMonth, st.wDay, st.wHour,
               st.wMinute, st.wSecond);

    std::wstring base = folder + L"\\" + name + stamp;
    std::wstring path = base + L".png";
    for (int i = 2; GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; i++) {
        path = base + L" (" + std::to_wstring(i) + L").png";
    }
    return path;
}

static void TakeScreenshot(HWND hwnd) {
    RECT wr;
    if (!GetWindowRect(hwnd, &wr)) return;
    int w = wr.right - wr.left, h = wr.bottom - wr.top;
    if (w <= 0 || h <= 0) return;

    // Render the whole window (incl. GPU content) into a bitmap.
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP full = CreateCompatibleBitmap(screen, w, h);
    HGDIOBJ old = SelectObject(mem, full);
    BOOL printed = PrintWindow(hwnd, mem, PW_RENDERFULLCONTENT);
    if (!printed) printed = PrintWindow(hwnd, mem, 0);
    SelectObject(mem, old);

    if (!printed) {
        Wh_Log(L"PrintWindow failed for %p", hwnd);
        DeleteObject(full);
        DeleteDC(mem);
        ReleaseDC(nullptr, screen);
        MessageBeep(MB_ICONWARNING);
        return;
    }

    // Crop the invisible resize borders (and the off-screen part of maximized windows).
    RECT crop{0, 0, w, h};
    RECT frame;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))) &&
        frame.right - frame.left <= w && frame.bottom - frame.top <= h) {
        crop = {frame.left - wr.left, frame.top - wr.top, frame.right - wr.left, frame.bottom - wr.top};
    }
    if (IsZoomed(hwnd)) {
        MONITORINFO mi{.cbSize = sizeof(mi)};
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
            crop.left = std::max(crop.left, mi.rcWork.left - wr.left);
            crop.top = std::max(crop.top, mi.rcWork.top - wr.top);
            crop.right = std::min(crop.right, mi.rcWork.right - wr.left);
            crop.bottom = std::min(crop.bottom, mi.rcWork.bottom - wr.top);
        }
    }
    int cw = crop.right - crop.left, ch = crop.bottom - crop.top;

    HBITMAP shot = full;
    if (cw > 0 && ch > 0 && (cw != w || ch != h)) {
        HDC src = CreateCompatibleDC(screen);
        HDC dst = CreateCompatibleDC(screen);
        shot = CreateCompatibleBitmap(screen, cw, ch);
        HGDIOBJ o1 = SelectObject(src, full);
        HGDIOBJ o2 = SelectObject(dst, shot);
        BitBlt(dst, 0, 0, cw, ch, src, crop.left, crop.top, SRCCOPY);
        SelectObject(src, o1);
        SelectObject(dst, o2);
        DeleteDC(src);
        DeleteDC(dst);
        DeleteObject(full);
    }
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);

    bool any = false;
    if (g_settings.shotToClipboard && CopyToClipboard(hwnd, shot)) any = true;
    if (g_settings.shotToFile) {
        std::wstring path = ScreenshotPath(hwnd);
        if (!path.empty() && SavePng(shot, path)) {
            any = true;
            Wh_Log(L"Saved %s", path.c_str());
        } else {
            Wh_Log(L"Saving screenshot failed");
        }
    }
    DeleteObject(shot);
    MessageBeep(any ? MB_OK : MB_ICONWARNING);
}

// ---------------------------------------------------------------------------
// System menu

static void InsertSeparator(HMENU menu, int pos) {
    MENUITEMINFOW mii{.cbSize = sizeof(mii), .fMask = MIIM_FTYPE | MIIM_ID,
                      .fType = MFT_SEPARATOR, .wID = kCmdSeparator};
    InsertMenuItemW(menu, pos < 0 ? GetMenuItemCount(menu) : pos, TRUE, &mii);
}

static void EnsureMenuItem(HWND hwnd, HMENU sysMenu) {
    if (!sysMenu || !IsMenu(sysMenu)) return;

    UINT hideFlags = MF_BYCOMMAND | MF_STRING | (IsHidden(hwnd) ? MF_CHECKED : MF_UNCHECKED);

    if (GetMenuState(sysMenu, kCmdToggle, MF_BYCOMMAND) != (UINT)-1) {
        // Already there: refresh texts and check mark.
        ModifyMenuW(sysMenu, kCmdToggle, hideFlags, kCmdToggle, g_settings.hideText.c_str());
        if (GetMenuState(sysMenu, kCmdScreenshot, MF_BYCOMMAND) != (UINT)-1) {
            ModifyMenuW(sysMenu, kCmdScreenshot, MF_BYCOMMAND | MF_STRING, kCmdScreenshot,
                        g_settings.shotText.c_str());
            return;
        }
        // Menu from an older version of the mod: rebuild.
        DeleteMenu(sysMenu, kCmdToggle, MF_BYCOMMAND);
        DeleteMenu(sysMenu, kCmdSeparator, MF_BYCOMMAND);
    }

    // Insert just above "Close" (and its separator) when possible, else append.
    int count = GetMenuItemCount(sysMenu);
    int closePos = -1;
    for (int i = 0; i < count; i++) {
        if (GetMenuItemID(sysMenu, i) == SC_CLOSE) { closePos = i; break; }
    }

    int pos = -1;
    if (closePos > 0) {
        MENUITEMINFOW mii{.cbSize = sizeof(mii), .fMask = MIIM_FTYPE};
        pos = closePos;
        if (GetMenuItemInfoW(sysMenu, closePos - 1, TRUE, &mii) && (mii.fType & MFT_SEPARATOR)) {
            pos = closePos - 1;
        }
    }
    if (pos < 0) pos = GetMenuItemCount(sysMenu);

    // Result: separator, Screenshot, Hide from screen capture, (existing separator), Close.
    InsertMenuW(sysMenu, pos, MF_BYPOSITION | hideFlags, kCmdToggle, g_settings.hideText.c_str());
    InsertMenuW(sysMenu, pos, MF_BYPOSITION | MF_STRING, kCmdScreenshot, g_settings.shotText.c_str());
    InsertSeparator(sysMenu, pos);
}

static void PrepareSystemMenu(HWND hwnd) {
    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (!root) return;
    EnsureMenuItem(root, GetSystemMenu(root, FALSE));
}

static void RemoveMenuItems(HWND hwnd) {
    HMENU sysMenu = GetSystemMenu(hwnd, FALSE);
    if (!sysMenu) return;
    DeleteMenu(sysMenu, kCmdToggle, MF_BYCOMMAND);
    DeleteMenu(sysMenu, kCmdScreenshot, MF_BYCOMMAND);
    DeleteMenu(sysMenu, kCmdSeparator, MF_BYCOMMAND);
}

// ---------------------------------------------------------------------------
// DefWindowProc hook: every standard system menu path goes through here
// (caption right-click, Alt+Space, taskbar Shift+right-click).

#ifndef WM_POPUPSYSTEMMENU
#define WM_POPUPSYSTEMMENU 0x0313
#endif

static bool HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* result) {
    switch (msg) {
        case WM_NCRBUTTONDOWN:
        case WM_NCRBUTTONUP:
        case WM_CONTEXTMENU:
        case WM_POPUPSYSTEMMENU:
        case WM_INITMENU:
            PrepareSystemMenu(hwnd);
            break;

        case WM_INITMENUPOPUP:
            if (HIWORD(lParam)) PrepareSystemMenu(hwnd);
            break;

        case WM_SYSCOMMAND: {
            UINT cmd = (UINT)(wParam & 0xFFF0);
            if (cmd == SC_KEYMENU || cmd == SC_MOUSEMENU) {
                PrepareSystemMenu(hwnd);
            } else if (cmd == kCmdToggle) {
                HWND root = GetAncestor(hwnd, GA_ROOT);
                if (root) ToggleFromMenu(root);
                *result = 0;
                return true;
            } else if (cmd == kCmdScreenshot) {
                HWND root = GetAncestor(hwnd, GA_ROOT);
                if (root) {
                    // Let the menu fade out before rendering the window.
                    UpdateWindow(root);
                    TakeScreenshot(root);
                }
                *result = 0;
                return true;
            }
            break;
        }

        case WM_SHOWWINDOW:
            if (wParam) ApplyRules(hwnd);
            break;

        case WM_WINDOWPOSCHANGED:
            // SetWindowPos(SWP_SHOWWINDOW) shows a window without WM_SHOWWINDOW.
            if (((WINDOWPOS*)lParam)->flags & SWP_SHOWWINDOW) ApplyRules(hwnd);
            break;
    }
    return false;
}

// Runs after the default handling, when the new title is already set.
static void AfterMessage(HWND hwnd, UINT msg) {
    if (msg == WM_SETTEXT && !g_settings.titleRules.empty()) ApplyRules(hwnd);
}

using DefWindowProc_t = LRESULT(WINAPI*)(HWND, UINT, WPARAM, LPARAM);
DefWindowProc_t DefWindowProcW_Original;
DefWindowProc_t DefWindowProcA_Original;

LRESULT WINAPI DefWindowProcW_Hook(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT r;
    if (HandleMessage(hwnd, msg, wParam, lParam, &r)) return r;
    r = DefWindowProcW_Original(hwnd, msg, wParam, lParam);
    AfterMessage(hwnd, msg);
    return r;
}

LRESULT WINAPI DefWindowProcA_Hook(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT r;
    if (HandleMessage(hwnd, msg, wParam, lParam, &r)) return r;
    r = DefWindowProcA_Original(hwnd, msg, wParam, lParam);
    AfterMessage(hwnd, msg);
    return r;
}

// Apps with custom title bars (Chromium, etc.) show the system menu themselves.
using TrackPopupMenuEx_t = BOOL(WINAPI*)(HMENU, UINT, int, int, HWND, LPTPMPARAMS);
TrackPopupMenuEx_t TrackPopupMenuEx_Original;

BOOL WINAPI TrackPopupMenuEx_Hook(HMENU menu, UINT flags, int x, int y, HWND hwnd, LPTPMPARAMS params) {
    if (hwnd) {
        HWND root = GetAncestor(hwnd, GA_ROOT);
        if (root && menu == GetSystemMenu(root, FALSE)) EnsureMenuItem(root, menu);
    }
    return TrackPopupMenuEx_Original(menu, flags, x, y, hwnd, params);
}

using TrackPopupMenu_t = BOOL(WINAPI*)(HMENU, UINT, int, int, int, HWND, const RECT*);
TrackPopupMenu_t TrackPopupMenu_Original;

BOOL WINAPI TrackPopupMenu_Hook(HMENU menu, UINT flags, int x, int y, int reserved, HWND hwnd, const RECT* rc) {
    if (hwnd) {
        HWND root = GetAncestor(hwnd, GA_ROOT);
        if (root && menu == GetSystemMenu(root, FALSE)) EnsureMenuItem(root, menu);
    }
    return TrackPopupMenu_Original(menu, flags, x, y, reserved, hwnd, rc);
}

// ---------------------------------------------------------------------------

static std::wstring StringSetting(PCWSTR name, PCWSTR fallback) {
    PCWSTR v = Wh_GetStringSetting(name);
    std::wstring s = (v && *v) ? v : fallback;
    Wh_FreeStringSetting(v);
    return s;
}

static void LoadSettings() {
    g_settings.hideText = StringSetting(L"menuText", L"Hide from screen capture");
    g_settings.shotText = StringSetting(L"screenshotText", L"Screenshot");
    g_settings.shotFolder = StringSetting(L"screenshotFolder", L"");
    g_settings.shotToClipboard = Wh_GetIntSetting(L"screenshotToClipboard") != 0;
    g_settings.shotToFile = Wh_GetIntSetting(L"screenshotToFile") != 0;

    WCHAR path[MAX_PATH];
    DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring exe(path, len);
    size_t slash = exe.find_last_of(L"\\/");
    if (slash != std::wstring::npos) exe = exe.substr(slash + 1);
    exe = Lower(exe);

    // Keep only the rows whose process matches this one; the title is checked per window.
    g_settings.titleRules.clear();
    for (int i = 0; i < 1000; i++) {
        std::wstring process = Lower(StringSetting(
            (L"hiddenWindows[" + std::to_wstring(i) + L"].process").c_str(), L""));
        std::wstring title = Lower(StringSetting(
            (L"hiddenWindows[" + std::to_wstring(i) + L"].title").c_str(), L""));
        auto trim = [](std::wstring& s) {
            while (!s.empty() && iswspace(s.back())) s.pop_back();
            while (!s.empty() && iswspace(s.front())) s.erase(s.begin());
        };
        trim(process);
        trim(title);
        if (process.empty() && title.empty()) break;  // end of list

        bool processMatches =
            process.empty() || Glob(process.c_str(), exe.c_str()) ||
            (process.find(L'.') == std::wstring::npos && Glob((process + L".exe").c_str(), exe.c_str()));
        if (processMatches) g_settings.titleRules.push_back(title);
    }
    if (!g_settings.titleRules.empty()) {
        Wh_Log(L"%s: %d hide rule(s) apply", exe.c_str(), (int)g_settings.titleRules.size());
    }
}

struct EnumCtx { bool restore; };

static BOOL CALLBACK EnumOwnWindows(HWND hwnd, LPARAM lParam) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    auto* ctx = (EnumCtx*)lParam;

    if (ctx->restore) {
        Mark mark = GetMark(hwnd);
        if (mark == kManualHidden || mark == kRuleHidden) SetHidden(hwnd, false, kNoMark);
        else SetMark(hwnd, kNoMark);
        RemoveMenuItems(hwnd);
    } else if (IsWindowVisible(hwnd)) {
        // Settings changed: hide new matches, unhide windows whose row was removed.
        ApplyRules(hwnd);
    }
    return TRUE;
}

static void* GetUser32Proc(const char* name) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) user32 = LoadLibraryW(L"user32.dll");
    return user32 ? (void*)GetProcAddress(user32, name) : nullptr;
}

BOOL Wh_ModInit() {
    LoadSettings();

    void* p;
    if ((p = GetUser32Proc("DefWindowProcW")))
        Wh_SetFunctionHook(p, (void*)DefWindowProcW_Hook, (void**)&DefWindowProcW_Original);
    if ((p = GetUser32Proc("DefWindowProcA")))
        Wh_SetFunctionHook(p, (void*)DefWindowProcA_Hook, (void**)&DefWindowProcA_Original);
    if ((p = GetUser32Proc("TrackPopupMenuEx")))
        Wh_SetFunctionHook(p, (void*)TrackPopupMenuEx_Hook, (void**)&TrackPopupMenuEx_Original);
    if ((p = GetUser32Proc("TrackPopupMenu")))
        Wh_SetFunctionHook(p, (void*)TrackPopupMenu_Hook, (void**)&TrackPopupMenu_Original);

    return TRUE;
}

void Wh_ModAfterInit() {
    EnumCtx ctx{false};
    EnumWindows(EnumOwnWindows, (LPARAM)&ctx);
}

void Wh_ModSettingsChanged() {
    LoadSettings();
    EnumCtx ctx{false};
    EnumWindows(EnumOwnWindows, (LPARAM)&ctx);
}

void Wh_ModUninit() {
    EnumCtx ctx{true};
    EnumWindows(EnumOwnWindows, (LPARAM)&ctx);
}
