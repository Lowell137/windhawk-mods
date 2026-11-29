// ==WindhawkMod==
// @id              snip-plus
// @name            Snip Plus (Google Lens + catbox)
// @description     Google Lens in the Win+Shift+S bar next to Color picker; upload-and-copy-link in the Quick markup toolbar
// @version         0.11
// @author          lowell
// @include         SnippingTool.exe
// @architecture    x86-64
// @compilerOptions -ldwmapi -lole32 -loleaut32 -lruntimeobject -lwinhttp -lshell32 -lwindowscodecs -luuid
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Snip Plus

- **Google Lens**, in the Win+Shift+S bar right before Color picker. Works
  like Color picker: click it (it lights up), then select an area. The snip
  is put on litterbox for 1 hour (anyone with that link can see it until
  then) and Google Lens opens it by URL in your default browser. Click again
  to cancel.
- **Copy link**, in the Quick markup toolbar right after "Visual Search with
  Bing". Presses Capture, uploads the snip to catbox.moe (or litterbox, which
  expires) and copies the link. A notification shows the link.

Uploads are public: anyone with the link can see the image. Anonymous catbox
uploads can't be deleted; set your catbox userhash to upload into your account
instead, or pick litterbox for links that expire.

The snip is taken from the clipboard, so keep Snipping Tool's automatic copy
on (it is by default).
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- lensButton: true
  $name: Google Lens button
- uploadButton: true
  $name: Upload button
- uploadHost: catbox
  $name: Upload host
  $options:
  - catbox: catbox.moe (permanent)
  - litterbox: litterbox.catbox.moe (expiring)
- litterboxTime: 24h
  $name: Litterbox expiry
  $options:
  - 1h: 1 hour
  - 12h: 12 hours
  - 24h: 24 hours
  - 72h: 72 hours
- catboxUserhash: ""
  $name: Catbox userhash (optional)
  $description: Uploads go to your catbox account so you can delete them later. Leave empty for anonymous uploads.
- openAfterUpload: false
  $name: Open the link in the browser after uploading
*/
// ==/WindhawkModSettings==

#include <xamlom.h>

#include <windhawk_utils.h>

#include <cstdarg>
#include <cwchar>

// Also sent to OutputDebugString, so it can be read with a debug output
// viewer even when Windhawk's mod logging is off.
inline void SnipDebugLog(PCWSTR format, ...) {
    WCHAR buffer[1024];
    va_list args;
    va_start(args, format);
    _vsnwprintf_s(buffer, _TRUNCATE, format, args);
    va_end(args);
    OutputDebugStringW(buffer);
}

#ifdef WH_MOD
#undef Wh_Log
#define Wh_Log(message, ...)                                              \
    do {                                                                  \
        if (InternalWh_IsLogEnabled(InternalWhModPtr)) {                  \
            InternalWh_Log_Wrapper(L"[%d:%S]: " message, __LINE__,        \
                                   __FUNCTION__, ##__VA_ARGS__);          \
        }                                                                 \
        SnipDebugLog(L"[snip-plus %d:%S] " message L"\n", __LINE__,       \
                     __FUNCTION__, ##__VA_ARGS__);                        \
    } while (0)
#endif

#include <dwmapi.h>
#include <shellapi.h>
#include <wincodec.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#undef GetCurrentTime

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Notifications.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Windows.UI.Xaml.Automation.Peers.h>
#include <winrt/Windows.UI.Xaml.Automation.Provider.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Markup.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.h>

namespace wf = winrt::Windows::Foundation;
namespace wux = winrt::Windows::UI::Xaml;
namespace wuxc = wux::Controls;
namespace wuxm = wux::Media;
namespace wuxa = wux::Automation;

////////////////////////////////////////////////////////////////////////////////
// Settings

struct Settings {
    bool lensButton = true;
    bool uploadButton = true;
    bool useLitterbox = false;
    std::wstring litterboxTime = L"24h";
    std::wstring catboxUserhash;
    bool openAfterUpload = false;
};

std::mutex g_settingsMutex;
Settings g_settings;

Settings GetSettings() {
    std::lock_guard lock(g_settingsMutex);
    return g_settings;
}

void LoadSettings() {
    Settings s;
    s.lensButton = Wh_GetIntSetting(L"lensButton") != 0;
    s.uploadButton = Wh_GetIntSetting(L"uploadButton") != 0;

    PCWSTR host = Wh_GetStringSetting(L"uploadHost");
    s.useLitterbox = wcscmp(host, L"litterbox") == 0;
    Wh_FreeStringSetting(host);

    PCWSTR time = Wh_GetStringSetting(L"litterboxTime");
    if (wcscmp(time, L"1h") == 0 || wcscmp(time, L"12h") == 0 ||
        wcscmp(time, L"24h") == 0 || wcscmp(time, L"72h") == 0) {
        s.litterboxTime = time;
    }
    Wh_FreeStringSetting(time);

    PCWSTR userhash = Wh_GetStringSetting(L"catboxUserhash");
    s.catboxUserhash = userhash;
    Wh_FreeStringSetting(userhash);
    // Trim whitespace pasted along with the hash.
    while (!s.catboxUserhash.empty() && iswspace(s.catboxUserhash.back())) {
        s.catboxUserhash.pop_back();
    }
    while (!s.catboxUserhash.empty() && iswspace(s.catboxUserhash.front())) {
        s.catboxUserhash.erase(s.catboxUserhash.begin());
    }

    s.openAfterUpload = Wh_GetIntSetting(L"openAfterUpload") != 0;

    std::lock_guard lock(g_settingsMutex);
    g_settings = std::move(s);
}

////////////////////////////////////////////////////////////////////////////////
// Small helpers

HMODULE GetCurrentModuleHandle() {
    HMODULE module;
    if (!GetModuleHandleEx(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&GetCurrentModuleHandle),
                           &module)) {
        return nullptr;
    }
    return module;
}

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) {
        return {};
    }
    int len = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr,
                                  0, nullptr, nullptr);
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), len,
                        nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    int len =
        MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring out(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), len);
    return out;
}

std::wstring UrlEncode(const std::wstring& s) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string utf8 = WideToUtf8(s);
    std::wstring out;
    for (unsigned char c : utf8) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += (wchar_t)c;
        } else {
            out += L'%';
            out += (wchar_t)kHex[c >> 4];
            out += (wchar_t)kHex[c & 15];
        }
    }
    return out;
}

std::wstring Trim(std::wstring s) {
    while (!s.empty() && iswspace(s.back())) {
        s.pop_back();
    }
    size_t start = 0;
    while (start < s.size() && iswspace(s[start])) {
        start++;
    }
    return s.substr(start);
}

bool StartsWith(const std::wstring& s, PCWSTR prefix) {
    return s.rfind(prefix, 0) == 0;
}

////////////////////////////////////////////////////////////////////////////////
// HTTP (WinHTTP)

constexpr WCHAR kUserAgent[] =
    L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, "
    L"like Gecko) Chrome/131.0.0.0 Safari/537.36";

struct HttpResult {
    DWORD error = 0;
    DWORD status = 0;
    std::string body;
    std::wstring location;
};

HttpResult HttpPost(PCWSTR host,
                    const std::wstring& path,
                    const std::string& contentType,
                    const std::string& body,
                    bool followRedirects) {
    HttpResult result;

    HINTERNET session =
        WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        // Older systems: fall back to the default proxy setting.
        session = WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session) {
        result.error = GetLastError();
        return result;
    }

    WinHttpSetTimeouts(session, 10000, 15000, 60000, 60000);

    HINTERNET connect =
        WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET request = nullptr;

    if (!connect) {
        result.error = GetLastError();
        goto done;
    }

    request = WinHttpOpenRequest(connect, L"POST", path.c_str(), nullptr,
                                 WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES,
                                 WINHTTP_FLAG_SECURE);
    if (!request) {
        result.error = GetLastError();
        goto done;
    }

    if (!followRedirects) {
        DWORD option = WINHTTP_DISABLE_REDIRECTS;
        WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &option,
                         sizeof(option));
    }

    {
        std::wstring headers = L"Content-Type: " + Utf8ToWide(contentType);
        if (!WinHttpSendRequest(request, headers.c_str(), (DWORD)-1L,
                                (LPVOID)body.data(), (DWORD)body.size(),
                                (DWORD)body.size(), 0) ||
            !WinHttpReceiveResponse(request, nullptr)) {
            result.error = GetLastError();
            goto done;
        }
    }

    {
        DWORD status = 0;
        DWORD size = sizeof(status);
        WinHttpQueryHeaders(request,
                            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                            WINHTTP_NO_HEADER_INDEX);
        result.status = status;
    }

    {
        DWORD size = 0;
        WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION,
                            WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &size,
                            WINHTTP_NO_HEADER_INDEX);
        if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && size > 0) {
            std::wstring location(size / sizeof(WCHAR), L'\0');
            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION,
                                    WINHTTP_HEADER_NAME_BY_INDEX,
                                    location.data(), &size,
                                    WINHTTP_NO_HEADER_INDEX)) {
                location.resize(size / sizeof(WCHAR));
                result.location = location;
            }
        }
    }

    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available) || available == 0) {
            break;
        }
        if (result.body.size() + available > 1024 * 1024) {
            break;  // Responses here are short; don't hold on to junk.
        }
        size_t offset = result.body.size();
        result.body.resize(offset + available);
        DWORD read = 0;
        if (!WinHttpReadData(request, result.body.data() + offset, available,
                             &read)) {
            result.body.resize(offset);
            break;
        }
        result.body.resize(offset + read);
    }

done:
    if (request) {
        WinHttpCloseHandle(request);
    }
    if (connect) {
        WinHttpCloseHandle(connect);
    }
    WinHttpCloseHandle(session);
    return result;
}

struct FormPart {
    std::string name;
    std::string value;
    std::string fileName;  // Non-empty for a file part.
    std::string contentType;
};

std::string BuildMultipart(const std::vector<FormPart>& parts,
                           std::string* contentType) {
    char boundary[64];
    sprintf_s(boundary, "----SnipPlus%08lX%08lX", GetTickCount(),
              GetCurrentThreadId());

    std::string body;
    for (const auto& part : parts) {
        body += "--";
        body += boundary;
        body += "\r\nContent-Disposition: form-data; name=\"";
        body += part.name;
        body += "\"";
        if (!part.fileName.empty()) {
            body += "; filename=\"";
            body += part.fileName;
            body += "\"\r\nContent-Type: ";
            body += part.contentType;
        }
        body += "\r\n\r\n";
        body += part.value;
        body += "\r\n";
    }
    body += "--";
    body += boundary;
    body += "--\r\n";

    *contentType = std::string("multipart/form-data; boundary=") + boundary;
    return body;
}

std::string BytesToString(const std::vector<BYTE>& bytes) {
    return std::string(reinterpret_cast<const char*>(bytes.data()),
                       bytes.size());
}

// Returns the link, or an empty string with `error` set.
std::wstring UploadToHost(const std::vector<BYTE>& png,
                          bool litterbox,
                          const std::wstring& litterboxTime,
                          const std::wstring& userhash,
                          std::wstring* error) {
    std::vector<FormPart> parts;
    parts.push_back({"reqtype", "fileupload", "", ""});
    if (litterbox) {
        parts.push_back({"time", WideToUtf8(litterboxTime), "", ""});
    } else if (!userhash.empty()) {
        parts.push_back({"userhash", WideToUtf8(userhash), "", ""});
    }
    parts.push_back({"fileToUpload", BytesToString(png), "snip.png", "image/png"});

    std::string contentType;
    std::string body = BuildMultipart(parts, &contentType);

    HttpResult r =
        litterbox ? HttpPost(L"litterbox.catbox.moe",
                             L"/resources/internals/api.php", contentType,
                             body, true)
                  : HttpPost(L"catbox.moe", L"/user/api.php", contentType,
                             body, true);

    if (r.error) {
        *error = L"Network error " + std::to_wstring(r.error);
        return {};
    }

    std::wstring text = Trim(Utf8ToWide(r.body));
    if (r.status != 200 || !StartsWith(text, L"https://")) {
        *error = L"Upload failed (HTTP " + std::to_wstring(r.status) + L")";
        if (!text.empty()) {
            *error += L": " + text.substr(0, 120);
        }
        return {};
    }

    return text;
}

// Returns the Google results URL for the image, or an empty string.
std::wstring LensUpload(const std::vector<BYTE>& png, std::wstring* error) {
    WCHAR locale[LOCALE_NAME_MAX_LENGTH] = L"en";
    GetUserDefaultLocaleName(locale, ARRAYSIZE(locale));
    std::wstring lang = locale;
    lang = lang.substr(0, lang.find(L'-'));
    if (lang.empty()) {
        lang = L"en";
    }

    std::vector<FormPart> parts;
    parts.push_back(
        {"encoded_image", BytesToString(png), "snip.png", "image/png"});
    std::string contentType;
    std::string body = BuildMultipart(parts, &contentType);

    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULONGLONG unixMs =
        ((((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime) -
         116444736000000000ULL) /
        10000;

    std::wstring path = L"/v3/upload?hl=" + UrlEncode(lang) +
                        L"&re=df&st=" + std::to_wstring(unixMs) +
                        L"&ep=gsbubb";

    HttpResult r =
        HttpPost(L"lens.google.com", path, contentType, body, false);
    if (r.error) {
        *error = L"Network error " + std::to_wstring(r.error);
        return {};
    }

    if (r.status >= 300 && r.status < 400 && StartsWith(r.location, L"https://")) {
        return r.location;
    }

    *error = L"Google Lens returned HTTP " + std::to_wstring(r.status);
    return {};
}

////////////////////////////////////////////////////////////////////////////////
// Clipboard

bool OpenClipboardWithRetry(HWND hWnd) {
    for (int i = 0; i < 40; i++) {
        if (OpenClipboard(hWnd)) {
            return true;
        }
        Sleep(50);
    }
    return false;
}

std::vector<BYTE> EncodeHBitmapToPng(HBITMAP hBitmap) {
    std::vector<BYTE> out;

    winrt::com_ptr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(factory.put())))) {
        return out;
    }

    winrt::com_ptr<IWICBitmap> bitmap;
    if (FAILED(factory->CreateBitmapFromHBITMAP(hBitmap, nullptr,
                                                WICBitmapIgnoreAlpha,
                                                bitmap.put()))) {
        return out;
    }

    winrt::com_ptr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.put()))) {
        return out;
    }

    winrt::com_ptr<IWICBitmapEncoder> encoder;
    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                      encoder.put())) ||
        FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(frame.put(), nullptr)) ||
        FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->WriteSource(bitmap.get(), nullptr)) ||
        FAILED(frame->Commit()) || FAILED(encoder->Commit())) {
        return out;
    }

    STATSTG stat{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) {
        return out;
    }

    LARGE_INTEGER zero{};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    out.resize((size_t)stat.cbSize.QuadPart);
    ULONG read = 0;
    if (FAILED(stream->Read(out.data(), (ULONG)out.size(), &read))) {
        out.clear();
        return out;
    }
    out.resize(read);
    return out;
}

std::vector<BYTE> ReadClipboardImageAsPng() {
    std::vector<BYTE> out;
    if (!OpenClipboardWithRetry(nullptr)) {
        return out;
    }

    UINT pngFormat = RegisterClipboardFormat(L"PNG");
    if (pngFormat && IsClipboardFormatAvailable(pngFormat)) {
        if (HANDLE h = GetClipboardData(pngFormat)) {
            SIZE_T size = GlobalSize(h);
            if (const BYTE* p = (const BYTE*)GlobalLock(h)) {
                // Only trust it if it really is a PNG.
                if (size > 8 && memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0) {
                    out.assign(p, p + size);
                }
                GlobalUnlock(h);
            }
        }
    }

    if (out.empty() && IsClipboardFormatAvailable(CF_BITMAP)) {
        if (HBITMAP hBitmap = (HBITMAP)GetClipboardData(CF_BITMAP)) {
            out = EncodeHBitmapToPng(hBitmap);
        }
    }

    CloseClipboard();
    return out;
}

bool SetClipboardText(const std::wstring& text) {
    // EmptyClipboard with no owner window makes SetClipboardData fail, so own
    // it with a throwaway message-only window. The text stays on the clipboard
    // after the window is gone.
    HWND hWnd = CreateWindowEx(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                               nullptr, nullptr, nullptr);
    if (!hWnd) {
        return false;
    }

    bool ok = false;
    if (OpenClipboardWithRetry(hWnd)) {
        EmptyClipboard();
        size_t bytes = (text.size() + 1) * sizeof(WCHAR);
        if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
            if (void* p = GlobalLock(h)) {
                memcpy(p, text.c_str(), bytes);
                GlobalUnlock(h);
                ok = SetClipboardData(CF_UNICODETEXT, h) != nullptr;
            }
            if (!ok) {
                GlobalFree(h);
            }
        }
        CloseClipboard();
    }

    DestroyWindow(hWnd);
    return ok;
}

////////////////////////////////////////////////////////////////////////////////
// Notifications

std::wstring XmlEscape(const std::wstring& s) {
    std::wstring out;
    for (wchar_t c : s) {
        switch (c) {
            case L'&': out += L"&amp;"; break;
            case L'<': out += L"&lt;"; break;
            case L'>': out += L"&gt;"; break;
            case L'"': out += L"&quot;"; break;
            case L'\'': out += L"&apos;"; break;
            default: out += c; break;
        }
    }
    return out;
}

// Shown as a Snipping Tool notification (the process has package identity).
void ShowToast(const std::wstring& title, const std::wstring& body) {
    try {
        winrt::Windows::Data::Xml::Dom::XmlDocument doc;
        doc.LoadXml(
            L"<toast><visual><binding template='ToastGeneric'><text>" +
            XmlEscape(title) + L"</text><text>" + XmlEscape(body) +
            L"</text></binding></visual></toast>");
        winrt::Windows::UI::Notifications::ToastNotification toast(doc);
        winrt::Windows::UI::Notifications::ToastNotificationManager::
            CreateToastNotifier()
                .Show(toast);
    } catch (...) {
        Wh_Log(L"Toast failed: %08X", winrt::to_hresult());
    }
}

////////////////////////////////////////////////////////////////////////////////
// Capture bar and Quick markup buttons, per-UI-thread state
//
// Lens sits in the Win+Shift+S bar next to Color picker and works like it:
// click (it lights up), select an area. Snipping Tool copies the snip to the
// clipboard and the mod takes it from there. With Quick markup on, the snip
// isn't copied on its own, so the mod presses Capture for you.
//
// Upload (copy link) sits in the Quick markup toolbar next to "Visual Search
// with Bing": it presses Capture and uploads what that copies.

enum class ButtonKind { None = 0, Lens = 1, Upload = 2 };

enum class AnchorKind { AuxList, VisualSearch, CaptureButton };

// Temporary: log the XAML tree (names) to map out Snipping Tool's UI.
constexpr bool kDumpTree = false;

constexpr WCHAR kLensName[] = L"SnipPlusLensButton";
constexpr WCHAR kUploadName[] = L"SnipPlusUploadButton";
constexpr WCHAR kAuxListName[] = L"AuxiliaryModesToolbarButtonList";
constexpr WCHAR kVisualSearchName[] = L"VisualSearchButton";
constexpr WCHAR kCaptureButtonName[] = L"CaptureButton";

// Glyphs from Segoe Fluent Icons, the font Snipping Tool's own buttons use
// (Color picker EF3C, Text extractor F683).
constexpr WCHAR kGlyphLens[] = L"";  // Viewfinder with a lens.
constexpr WCHAR kGlyphLink[] = L"";  // Link.

struct InjectedButton {
    ButtonKind kind;
    winrt::weak_ref<wuxc::Primitives::ButtonBase> button;
    winrt::weak_ref<wuxc::Panel> parent;
    winrt::event_token clickToken{};
    // Set when the button went into a Grid as a new column.
    winrt::weak_ref<wuxc::ColumnDefinition> column;
    bool shownArmed = false;
};

struct PendingAnchor {
    winrt::weak_ref<wux::FrameworkElement> element;
    AnchorKind kind;
    int attempts = 0;
};

struct ThreadState {
    winrt::Windows::System::DispatcherQueueTimer timer{nullptr};
    winrt::event_token tickToken{};
    std::vector<InstanceHandle> pendingRelease;
    std::vector<PendingAnchor> pendingAnchors;
    std::vector<std::shared_ptr<InjectedButton>> buttons;
    // Quick markup's Capture button, once it shows up.
    winrt::weak_ref<wux::FrameworkElement> captureButton;
    ULONGLONG captureVisibleSince = 0;
};

thread_local ThreadState* t_state = nullptr;

std::mutex g_stateThreadsMutex;
std::unordered_set<DWORD> g_stateThreads;

std::atomic<bool> g_unloading{false};

// Which action is waiting for a snip, process wide.
std::atomic<int> g_armedKind{0};
std::atomic<bool> g_watcherRunning{false};
// Whether Capture was already pressed for the current Lens arm.
std::atomic<bool> g_autoCaptured{false};
// Watchers/jobs still running. Snipping Tool ends the Win+Shift+S process
// right after a snip, so its exit waits for these (see the exit hooks).
std::atomic<int> g_activeWork{0};

void OnTimerTick();

ThreadState* GetOrCreateThreadState() {
    if (t_state) {
        return t_state;
    }

    auto dispatcherQueue =
        winrt::Windows::System::DispatcherQueue::GetForCurrentThread();
    if (!dispatcherQueue) {
        return nullptr;
    }

    auto* state = new ThreadState();
    state->timer = dispatcherQueue.CreateTimer();
    state->timer.Interval(std::chrono::milliseconds{100});
    state->timer.IsRepeating(true);
    state->tickToken = state->timer.Tick(
        [](winrt::Windows::System::DispatcherQueueTimer const&,
           wf::IInspectable const&) { OnTimerTick(); });

    t_state = state;

    std::lock_guard lock(g_stateThreadsMutex);
    g_stateThreads.insert(GetCurrentThreadId());
    return state;
}

void StartTimer(ThreadState* state) {
    if (state && state->timer && !state->timer.IsRunning()) {
        state->timer.Start();
    }
}

std::wstring DefaultTip(ButtonKind kind) {
    if (kind == ButtonKind::Lens) {
        return L"Google Lens";
    }
    return GetSettings().useLitterbox ? L"Upload to litterbox and copy link"
                                      : L"Upload to catbox and copy link";
}

void ApplyArmedLook(InjectedButton& ib, bool armed) {
    ib.shownArmed = armed;
    auto buttonBase = ib.button.get();
    if (!buttonBase) {
        return;
    }

    std::wstring tip = armed ? DefaultTip(ib.kind) +
                                   L": select an area (click again to cancel)"
                             : DefaultTip(ib.kind);

    // Styled like Quick markup: the checked state is the accent fill, same
    // as Quick markup's own.
    if (auto toggle = buttonBase.try_as<wuxc::Primitives::ToggleButton>()) {
        toggle.IsChecked(armed);
        wuxc::ToolTipService::SetToolTip(toggle, winrt::box_value(tip));
        return;
    }

    auto button = buttonBase.try_as<wuxc::Button>();
    if (!button) {
        return;
    }

    // The item style's template may ignore Background, so the icon itself
    // turns the accent color too; that always shows.
    auto icon = button.Content().try_as<wuxc::FontIcon>();
    bool transparentBase = winrt::unbox_value_or<winrt::hstring>(
                               button.Tag(), L"") == L"transparent";

    if (armed) {
        auto accent =
            winrt::Windows::UI::ViewManagement::UISettings().GetColorValue(
                winrt::Windows::UI::ViewManagement::UIColorType::AccentLight2);
        if (icon) {
            icon.Foreground(wuxm::SolidColorBrush(accent));
        }
        auto background = accent;
        background.A = 0x40;
        button.Background(wuxm::SolidColorBrush(background));
        wuxc::ToolTipService::SetToolTip(
            button,
            winrt::box_value(DefaultTip(ib.kind) +
                             L": select an area (click again to cancel)"));
    } else {
        if (icon) {
            icon.ClearValue(wuxc::IconElement::ForegroundProperty());
        }
        if (transparentBase) {
            button.Background(wuxm::SolidColorBrush(
                winrt::Windows::UI::Colors::Transparent()));
        } else {
            button.ClearValue(wuxc::Control::BackgroundProperty());
        }
        wuxc::ToolTipService::SetToolTip(button,
                                         winrt::box_value(DefaultTip(ib.kind)));
    }
}

bool InvokeElement(wux::FrameworkElement const& element) {
    if (!element) {
        return false;
    }
    try {
        auto peer =
            wuxa::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(
                element);
        if (!peer) {
            return false;
        }
        auto pattern = peer.GetPattern(wuxa::Peers::PatternInterface::Invoke);
        if (auto invoke = pattern.try_as<wuxa::Provider::IInvokeProvider>()) {
            invoke.Invoke();
            return true;
        }
    } catch (...) {
        Wh_Log(L"Invoke failed: %08X", winrt::to_hresult());
    }
    return false;
}

////////////////////////////////////////////////////////////////////////////////
// Background work: wait for the snip, then send it

void RunJob(ButtonKind kind, const std::vector<BYTE>& png,
            const Settings& settings) {
    Wh_Log(L"Job: kind=%d, %zu bytes", (int)kind, png.size());

    if (kind == ButtonKind::Lens) {
        // A direct upload to lens.google.com ties the results to the mod's
        // own session, so the browser opens them without the image. Lens by
        // URL works from any browser: put a copy on litterbox for 1 hour.
        std::wstring error;
        std::wstring link = UploadToHost(png, true, L"1h", L"", &error);
        if (link.empty()) {
            Wh_Log(L"Lens: litterbox failed: %s", error.c_str());
            ShowToast(L"Google Lens failed", error);
            return;
        }
        std::wstring url =
            L"https://lens.google.com/uploadbyurl?url=" + UrlEncode(link);

        Wh_Log(L"Opening Lens results for %s", link.c_str());
        ShellExecute(nullptr, L"open", url.c_str(), nullptr, nullptr,
                     SW_SHOWNORMAL);
        return;
    }

    std::wstring error;
    std::wstring link =
        UploadToHost(png, settings.useLitterbox, settings.litterboxTime,
                     settings.catboxUserhash, &error);
    if (link.empty()) {
        Wh_Log(L"Upload failed: %s", error.c_str());
        ShowToast(L"Upload failed", error);
        return;
    }

    bool copied = SetClipboardText(link);
    Wh_Log(L"Uploaded: %s (copied=%d)", link.c_str(), copied);
    if (settings.openAfterUpload) {
        ShellExecute(nullptr, L"open", link.c_str(), nullptr, nullptr,
                     SW_SHOWNORMAL);
    }

    ShowToast(copied ? L"Link copied" : L"Uploaded (couldn't copy the link)",
              link);
}

bool IsWindowShown(HWND hWnd) {
    if (!IsWindow(hWnd) || !IsWindowVisible(hWnd)) {
        return false;
    }
    BOOL cloaked = FALSE;
    if (SUCCEEDED(DwmGetWindowAttribute(hWnd, DWMWA_CLOAKED, &cloaked,
                                        sizeof(cloaked))) &&
        cloaked) {
        return false;
    }
    return true;
}

struct WatchInfo {
    DWORD clipboardSeq;
    HWND overlay;
};

DWORD WINAPI WatcherThreadProc(LPVOID param) {
    std::unique_ptr<WatchInfo> info(static_cast<WatchInfo*>(param));
    HRESULT hrCo =
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    ULONGLONG start = GetTickCount64();
    ULONGLONG hiddenSince = 0;
    ButtonKind kind = ButtonKind::None;
    bool captured = false;

    for (;;) {
        if (g_unloading) {
            break;
        }
        kind = (ButtonKind)g_armedKind.load();
        if (kind == ButtonKind::None) {
            break;  // Cancelled by clicking the button again.
        }
        if (GetClipboardSequenceNumber() != info->clipboardSeq) {
            captured = true;
            Sleep(150);  // Let Snipping Tool finish writing every format.
            kind = (ButtonKind)g_armedKind.load();
            break;
        }

        ULONGLONG now = GetTickCount64();
        // Closed without a snip (Esc, Close): give up shortly after.
        if (info->overlay && !IsWindowShown(info->overlay)) {
            if (!hiddenSince) {
                hiddenSince = now;
            } else if (now - hiddenSince > 2500) {
                break;
            }
        } else {
            hiddenSince = 0;
        }
        if (now - start > 3 * 60 * 1000) {
            break;
        }
        Sleep(50);
    }

    g_armedKind = 0;
    g_watcherRunning = false;

    if (captured && kind != ButtonKind::None && !g_unloading) {
        Settings settings = GetSettings();
        try {
            std::vector<BYTE> png = ReadClipboardImageAsPng();
            if (png.empty()) {
                // Something else was copied (e.g. Text extractor's text).
                Wh_Log(L"Clipboard changed but holds no image");
            } else {
                RunJob(kind, png, settings);
            }
        } catch (...) {
            Wh_Log(L"Job error %08X", winrt::to_hresult());
        }
    } else {
        Wh_Log(L"Watcher ended without a snip (kind=%d captured=%d)",
               (int)kind, captured);
    }

    if (SUCCEEDED(hrCo)) {
        CoUninitialize();
    }
    info.reset();

    Wh_Log(L"Watcher done");
    g_activeWork--;

    // Holds its own reference to the module, so that it can finish even if the
    // mod is unloaded meanwhile.
    FreeLibraryAndExitThread(GetCurrentModuleHandle(), 0);
}

HWND FindOverlayWindowOfCurrentThread() {
    // The user just clicked a button in the overlay, so it's in front.
    // (Snipping Tool keeps other, hidden XamlWindows around too.)
    HWND foreground = GetForegroundWindow();
    DWORD pid = 0;
    if (foreground && GetWindowThreadProcessId(foreground, &pid) &&
        pid == GetCurrentProcessId()) {
        return GetAncestor(foreground, GA_ROOT);
    }

    HWND found = nullptr;
    EnumThreadWindows(
        GetCurrentThreadId(),
        [](HWND hWnd, LPARAM lParam) -> BOOL {
            WCHAR className[64];
            if (IsWindowShown(hWnd) &&
                GetClassName(hWnd, className, ARRAYSIZE(className)) &&
                (_wcsicmp(className, L"XamlWindow") == 0 ||
                 _wcsicmp(className, L"SnipOverlayRootWindow") == 0)) {
                *(HWND*)lParam = hWnd;
                return FALSE;
            }
            return TRUE;
        },
        (LPARAM)&found);
    return found;
}

// Starts waiting for the clipboard to change from `clipboardSeq`.
bool StartWatcher(DWORD clipboardSeq) {
    if (g_watcherRunning.exchange(true)) {
        return true;  // Already waiting.
    }

    auto info = std::make_unique<WatchInfo>();
    info->clipboardSeq = clipboardSeq;
    info->overlay = FindOverlayWindowOfCurrentThread();
    Wh_Log(L"Watching (overlay %p)", info->overlay);

    HMODULE module = nullptr;
    GetModuleHandleEx(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                      reinterpret_cast<LPCWSTR>(&GetCurrentModuleHandle),
                      &module);

    g_activeWork++;
    HANDLE thread =
        CreateThread(nullptr, 0, WatcherThreadProc, info.get(), 0, nullptr);
    if (!thread) {
        g_activeWork--;
        if (module) {
            FreeLibrary(module);
        }
        g_watcherRunning = false;
        return false;
    }

    info.release();
    CloseHandle(thread);
    return true;
}

void OnButtonClick(const std::shared_ptr<InjectedButton>& ib) {
    if (g_unloading) {
        return;
    }

    ThreadState* state = t_state;

    if (ib->kind == ButtonKind::Upload) {
        // In the Quick markup toolbar: capture now, upload what gets copied.
        auto capture = state ? state->captureButton.get() : nullptr;
        if (!capture) {
            ShowToast(L"Upload", L"Couldn't find Snipping Tool's Capture button");
            return;
        }
        DWORD seq = GetClipboardSequenceNumber();
        g_armedKind = (int)ButtonKind::Upload;
        if (!StartWatcher(seq) || !InvokeElement(capture)) {
            g_armedKind = 0;
            ShowToast(L"Upload", L"Couldn't press Capture");
            return;
        }
        Wh_Log(L"Upload: Capture pressed");
        StartTimer(state);
        return;
    }

    // Lens in the capture bar: toggle waiting for a snip.
    if (g_armedKind == (int)ButtonKind::Lens) {
        g_armedKind = 0;
        Wh_Log(L"Lens cancelled");
    } else {
        g_autoCaptured = false;
        g_armedKind = (int)ButtonKind::Lens;
        Wh_Log(L"Armed Lens");
        if (!StartWatcher(GetClipboardSequenceNumber())) {
            g_armedKind = 0;
        }
    }

    // Show it right away rather than on the next tick.
    ApplyArmedLook(*ib, g_armedKind == (int)ButtonKind::Lens);
    StartTimer(state);
}

wux::FrameworkElement CreateIcon(ButtonKind kind) {
    wuxc::FontIcon icon;
    icon.FontFamily(wuxm::FontFamily(L"Segoe Fluent Icons, Segoe MDL2 Assets"));
    icon.FontSize(16);
    icon.Glyph(kind == ButtonKind::Lens ? kGlyphLens : kGlyphLink);
    return icon;
}

void CopyButtonLook(wuxc::Control const& button, wuxc::Control const& templ) {
    if (auto style = templ.Style()) {
        button.Style(style);
    }
    button.Width(templ.Width());
    button.Height(templ.Height());
    button.MinWidth(templ.MinWidth());
    button.MinHeight(templ.MinHeight());
    button.Padding(templ.Padding());
    button.HorizontalAlignment(templ.HorizontalAlignment());
    button.VerticalAlignment(templ.VerticalAlignment());
    button.HorizontalContentAlignment(templ.HorizontalContentAlignment());
    button.VerticalContentAlignment(templ.VerticalContentAlignment());
    button.CornerRadius(templ.CornerRadius());
}

bool IsNamed(wux::FrameworkElement const& element, PCWSTR name) {
    if (element.Name() == name) {
        return true;
    }
    return wuxa::AutomationProperties::GetAutomationId(element) == name;
}

wux::FrameworkElement FindChildNamed(wuxc::Panel const& panel, PCWSTR name) {
    for (auto const& child : panel.Children()) {
        if (auto fe = child.try_as<wux::FrameworkElement>()) {
            if (IsNamed(fe, name)) {
                return fe;
            }
        }
    }
    return nullptr;
}

wux::FrameworkElement FindDescendantNamed(wux::DependencyObject const& root,
                                          PCWSTR name,
                                          int depth = 0) {
    if (!root || depth > 20) {
        return nullptr;
    }
    int count = wuxm::VisualTreeHelper::GetChildrenCount(root);
    for (int i = 0; i < count; i++) {
        auto child = wuxm::VisualTreeHelper::GetChild(root, i);
        if (auto fe = child.try_as<wux::FrameworkElement>()) {
            if (fe.Name() == name) {
                return fe;
            }
        }
        if (auto found = FindDescendantNamed(child, name, depth + 1)) {
            return found;
        }
    }
    return nullptr;
}

// Searches the subtrees of the first few ancestors of `start`.
wux::FrameworkElement FindNamedNear(wux::FrameworkElement const& start,
                                    PCWSTR name) {
    wux::DependencyObject node = start;
    for (int i = 0; i < 5 && node; i++) {
        node = wuxm::VisualTreeHelper::GetParent(node);
        if (auto found = FindDescendantNamed(node, name)) {
            return found;
        }
    }
    return nullptr;
}

// Finds a resource the way {StaticResource} would: up the element tree,
// then the application.
wf::IInspectable LookupResource(wux::FrameworkElement const& start,
                                PCWSTR key) {
    auto boxedKey = winrt::box_value(key);
    wux::DependencyObject node = start;
    while (node) {
        if (auto fe = node.try_as<wux::FrameworkElement>()) {
            try {
                if (auto value = fe.Resources().TryLookup(boxedKey)) {
                    return value;
                }
            } catch (...) {
            }
        }
        node = wuxm::VisualTreeHelper::GetParent(node);
    }
    try {
        if (auto app = wux::Application::Current()) {
            return app.Resources().TryLookup(boxedKey);
        }
    } catch (...) {
    }
    return nullptr;
}

// The icon of Snipping Tool's own "Visual Search with Bing" button.
// The glyph lives in Snipping Tool's own icon font (Assets\SnSkFluent.ttf),
// not in Segoe Fluent Icons.
constexpr WCHAR kSnipFontFamily[] =
    L"ms-appx:///Assets/SnSkFluent.ttf#Snip and Sketch Fluent Icons";

wuxc::FontIcon CreateBingSearchIcon(wux::FrameworkElement const& context) {
    wuxc::FontIcon icon;
    if (auto style = LookupResource(context, L"SnippingToolFontIconStyle")
                         .try_as<wux::Style>()) {
        icon.Style(style);
        Wh_Log(L"SnippingToolFontIconStyle found");
    }

    auto glyph = winrt::unbox_value_or<winrt::hstring>(
        LookupResource(context, L"BingImageSearchGlyph"), L"");
    if (glyph.empty()) {
        Wh_Log(L"BingImageSearchGlyph not found, using fallback glyph");
        icon.FontFamily(
            wuxm::FontFamily(L"Segoe Fluent Icons, Segoe MDL2 Assets"));
        icon.Glyph(kGlyphLens);
        return icon;
    }

    Wh_Log(L"BingImageSearchGlyph = U+%04X", (unsigned)glyph[0]);
    icon.FontFamily(wuxm::FontFamily(kSnipFontFamily));
    icon.Glyph(glyph);
    return icon;
}

// Puts `button` right before or after `anchor` in the anchor's panel.
bool InsertNextTo(ThreadState* state,
                  wux::FrameworkElement const& anchor,
                  wuxc::Primitives::ButtonBase const& button,
                  ButtonKind kind,
                  bool beforeAnchor) {
    auto parentObj = wuxm::VisualTreeHelper::GetParent(anchor);
    auto panel = parentObj.try_as<wuxc::Panel>();
    if (!panel) {
        Wh_Log(L"Parent of the anchor isn't a Panel: %s",
               parentObj ? winrt::get_class_name(parentObj).c_str() : L"null");
        return false;
    }

    PCWSTR name = kind == ButtonKind::Lens ? kLensName : kUploadName;
    if (FindChildNamed(panel, name)) {
        return true;  // Already there.
    }

    auto children = panel.Children();
    uint32_t index = 0;
    if (!children.IndexOf(anchor, index)) {
        return false;
    }

    auto ib = std::make_shared<InjectedButton>();
    ib->kind = kind;

    if (auto grid = panel.try_as<wuxc::Grid>()) {
        if (grid.ColumnDefinitions().Size() == 0) {
            Wh_Log(L"Grid without columns, not injecting");
            return false;
        }
        int anchorColumn = wuxc::Grid::GetColumn(anchor);
        int at = beforeAnchor ? anchorColumn : anchorColumn + 1;

        // Make room: everything from `at` on moves one column right.
        for (auto const& child : children) {
            auto fe = child.try_as<wux::FrameworkElement>();
            if (!fe) {
                continue;
            }
            int col = wuxc::Grid::GetColumn(fe);
            int span = wuxc::Grid::GetColumnSpan(fe);
            if (col >= at) {
                wuxc::Grid::SetColumn(fe, col + 1);
            } else if (col + span - 1 >= at) {
                wuxc::Grid::SetColumnSpan(fe, span + 1);
            }
        }

        wuxc::ColumnDefinition def;
        def.Width(wux::GridLengthHelper::Auto());
        grid.ColumnDefinitions().InsertAt(at, def);
        wuxc::Grid::SetColumn(button, at);
        wuxc::Grid::SetRow(button, wuxc::Grid::GetRow(anchor));
        ib->column = winrt::make_weak(def);
    }

    children.InsertAt(beforeAnchor ? index : index + 1, button);

    ib->button = winrt::make_weak(button);
    ib->parent = winrt::make_weak(panel);

    std::weak_ptr<InjectedButton> weak = ib;
    ib->clickToken = button.Click(
        [weak](wf::IInspectable const&, wux::RoutedEventArgs const&) {
            if (auto ib = weak.lock()) {
                OnButtonClick(ib);
            }
        });

    state->buttons.push_back(ib);
    Wh_Log(L"Injected %s into %s", name,
           winrt::get_class_name(panel).c_str());
    return true;
}

// Returns false to retry on a later tick.
bool InjectLens(ThreadState* state, wux::FrameworkElement const& auxList) {
    if (!GetSettings().lensButton) {
        return true;
    }

    // A toggle styled exactly like Quick markup, so "waiting for a snip"
    // looks like Quick markup turned on (the Windows accent fill).
    static thread_local int s_attempts = 0;
    auto quickMarkup =
        FindNamedNear(auxList, L"LiveAnnotationModeToggleButton")
            .try_as<wuxc::AppBarToggleButton>();
    if (!quickMarkup && ++s_attempts < 10) {
        return false;
    }
    s_attempts = 0;

    wuxc::AppBarToggleButton button;
    button.Name(kLensName);
    if (quickMarkup) {
        CopyButtonLook(button, quickMarkup);
        button.Margin(quickMarkup.Margin());
        button.IsCompact(quickMarkup.IsCompact());
        button.LabelPosition(quickMarkup.LabelPosition());
    } else {
        Wh_Log(L"Lens: Quick markup button not found, default look");
        button.Width(32);
        button.Height(32);
        button.IsCompact(true);
    }
    // Put the icon where Quick markup keeps its own: its template may show
    // Content rather than Icon.
    auto icon = CreateBingSearchIcon(auxList);
    bool useIcon = true;
    if (quickMarkup) {
        auto qmIcon = quickMarkup.Icon();
        auto qmContent = quickMarkup.Content();
        Wh_Log(L"Quick markup: Icon=%s Content=%s",
               qmIcon ? winrt::get_class_name(qmIcon).c_str() : L"null",
               qmContent ? winrt::get_class_name(qmContent).c_str() : L"null");
        if (!qmIcon && qmContent) {
            useIcon = false;
            // Match the size of Quick markup's icon.
            if (auto qmFontIcon = qmContent.try_as<wuxc::FontIcon>()) {
                icon.FontSize(qmFontIcon.FontSize());
            }
        }
    }
    if (useIcon) {
        button.Icon(icon);
    } else {
        icon.HorizontalAlignment(wux::HorizontalAlignment::Center);
        icon.VerticalAlignment(wux::VerticalAlignment::Center);
        button.Content(icon);
    }
    button.Label(L"Google Lens");
    wuxa::AutomationProperties::SetName(button, L"Google Lens");
    wuxc::ToolTipService::SetToolTip(
        button, winrt::box_value(DefaultTip(ButtonKind::Lens)));

    InsertNextTo(state, auxList, button, ButtonKind::Lens, true);
    return true;
}

bool InjectUpload(ThreadState* state, wux::FrameworkElement const& visualSearch) {
    if (!GetSettings().uploadButton) {
        return true;
    }

    auto templ = visualSearch.try_as<wuxc::AppBarButton>();

    wuxc::AppBarButton button;
    button.Name(kUploadName);
    if (templ) {
        CopyButtonLook(button, templ);
        button.Margin(templ.Margin());
        button.IsCompact(templ.IsCompact());
        button.LabelPosition(templ.LabelPosition());
    }
    wuxc::FontIcon icon;
    icon.FontFamily(wuxm::FontFamily(L"Segoe Fluent Icons, Segoe MDL2 Assets"));
    icon.Glyph(kGlyphLink);
    button.Icon(icon);
    button.Label(L"Copy link");
    wuxa::AutomationProperties::SetName(button, L"Upload and copy link");
    wuxc::ToolTipService::SetToolTip(
        button, winrt::box_value(DefaultTip(ButtonKind::Upload)));

    InsertNextTo(state, visualSearch, button, ButtonKind::Upload, false);
    return true;
}

void RemoveButton(InjectedButton& ib) {
    auto button = ib.button.get();
    if (!button) {
        return;
    }

    button.Click(ib.clickToken);

    auto panel = ib.parent.get();
    if (!panel) {
        return;
    }

    auto children = panel.Children();
    uint32_t index = 0;
    if (children.IndexOf(button, index)) {
        children.RemoveAt(index);
    }

    auto grid = panel.try_as<wuxc::Grid>();
    auto def = ib.column.get();
    if (!grid || !def) {
        return;
    }

    auto defs = grid.ColumnDefinitions();
    uint32_t defIndex = 0;
    if (!defs.IndexOf(def, defIndex)) {
        return;
    }
    defs.RemoveAt(defIndex);

    for (auto const& child : children) {
        auto fe = child.try_as<wux::FrameworkElement>();
        if (!fe) {
            continue;
        }
        int col = wuxc::Grid::GetColumn(fe);
        int span = wuxc::Grid::GetColumnSpan(fe);
        if (col > (int)defIndex) {
            wuxc::Grid::SetColumn(fe, col - 1);
        } else if (col + span - 1 >= (int)defIndex && span > 1) {
            wuxc::Grid::SetColumnSpan(fe, span - 1);
        }
    }
}

////////////////////////////////////////////////////////////////////////////////
// XAML diagnostics (TAP) - based on the Windhawk styler mods by m417z

static constexpr GUID IID_IXamlDiagnosticsTestHooks = {
    0x735941a2,
    0x3ee3,
    0x495a,
    {0x8d, 0xa9, 0x97, 0x26, 0x27, 0x00, 0x30, 0x75}};

struct IXamlDiagnosticsTestHooks : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE UnregisterInstance(InstanceHandle handle) = 0;
    virtual HRESULT STDMETHODCALLTYPE
    TryGetDispatcherQueueForObject(InstanceHandle handle,
                                   void** dispatcherQueue) = 0;
};

class VisualTreeWatcher
    : public winrt::implements<VisualTreeWatcher,
                               IVisualTreeServiceCallback2,
                               winrt::non_agile> {
   public:
    VisualTreeWatcher(winrt::com_ptr<IUnknown> site)
        : m_xamlDiagnostics(site.as<IXamlDiagnostics>()) {
        Wh_Log(L"Constructing VisualTreeWatcher");

        HRESULT hr = m_xamlDiagnostics->QueryInterface(
            IID_IXamlDiagnosticsTestHooks, m_testHooks.put_void());
        if (FAILED(hr)) {
            Wh_Log(L"IXamlDiagnosticsTestHooks unavailable: %08X", hr);
        }

        // Advising from this thread can hang, so do it from a new one.
        HANDLE thread = CreateThread(
            nullptr, 0,
            [](LPVOID param) -> DWORD {
                auto watcher = reinterpret_cast<VisualTreeWatcher*>(param);
                HRESULT hr = watcher->m_xamlDiagnostics
                                 .as<IVisualTreeService3>()
                                 ->AdviseVisualTreeChange(watcher);
                watcher->Release();
                if (FAILED(hr)) {
                    Wh_Log(L"AdviseVisualTreeChange failed: %08X", hr);
                }
                return 0;
            },
            this, 0, nullptr);
        if (thread) {
            AddRef();
            CloseHandle(thread);
        }
    }

    void Unadvise() {
        HRESULT hr = m_xamlDiagnostics.as<IVisualTreeService3>()
                         ->UnadviseVisualTreeChange(this);
        if (FAILED(hr)) {
            Wh_Log(L"UnadviseVisualTreeChange failed: %08X", hr);
        }
    }

    void ReleaseHandle(InstanceHandle handle) {
        if (m_testHooks) {
            m_testHooks->UnregisterInstance(handle);
        }
    }

   private:
    HRESULT STDMETHODCALLTYPE
    OnVisualTreeChange(ParentChildRelation relation,
                       VisualElement element,
                       VisualMutationType mutationType) override try {
        if (g_unloading) {
            return S_OK;
        }

        ThreadState* state = GetOrCreateThreadState();
        if (!state) {
            return S_OK;  // Can't release safely here; leave it.
        }

        if (mutationType == Add && kDumpTree && element.Type) {
            // Temporary: map out the Quick markup toolbar.
            wf::IInspectable inspectable;
            if (SUCCEEDED(m_xamlDiagnostics->GetIInspectableFromHandle(
                    element.Handle, reinterpret_cast<::IInspectable**>(
                                        winrt::put_abi(inspectable))))) {
                if (auto fe = inspectable.try_as<wux::FrameworkElement>()) {
                    auto name = fe.Name();
                    auto aid = wuxa::AutomationProperties::GetAutomationId(fe);
                    auto aname = wuxa::AutomationProperties::GetName(fe);
                    if (!name.empty() || !aid.empty() || !aname.empty() ||
                        wcsstr(element.Type, L"Button")) {
                        Wh_Log(L"ADD %s | name=%s | aid=%s | aname=%s | parent=%llu self=%llu",
                               element.Type, name.c_str(), aid.c_str(),
                               aname.c_str(), relation.Parent, element.Handle);
                    }
                }
            }
        }

        if (mutationType == Add) {
            // Matched by name; types are only a cheap pre-filter.
            if (element.Type && (wcsstr(element.Type, L"List") ||
                                 wcsstr(element.Type, L"Button"))) {
                wf::IInspectable inspectable;
                if (SUCCEEDED(m_xamlDiagnostics->GetIInspectableFromHandle(
                        element.Handle,
                        reinterpret_cast<::IInspectable**>(
                            winrt::put_abi(inspectable))))) {
                    auto fe = inspectable.try_as<wux::FrameworkElement>();
                    auto name = fe ? fe.Name() : winrt::hstring{};
                    std::optional<AnchorKind> kind;
                    if (name == kAuxListName) {
                        kind = AnchorKind::AuxList;
                    } else if (name == kVisualSearchName) {
                        kind = AnchorKind::VisualSearch;
                    } else if (name == kCaptureButtonName) {
                        kind = AnchorKind::CaptureButton;
                    }
                    if (kind) {
                        Wh_Log(L"Found %s (%s)", name.c_str(), element.Type);
                        state->pendingAnchors.push_back(
                            {winrt::make_weak(fe), *kind});
                    }
                }
            }
            state->pendingRelease.push_back(element.Handle);
            if (relation.Parent) {
                state->pendingRelease.push_back(relation.Parent);
            }
        } else if (mutationType == Remove) {
            state->pendingRelease.push_back(element.Handle);
        }

        // The work itself runs from the timer, outside XAML's tree walk.
        StartTimer(state);
        return S_OK;
    } catch (...) {
        Wh_Log(L"OnVisualTreeChange error %08X", winrt::to_hresult());
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle,
                                                    VisualElementState,
                                                    LPCWSTR) noexcept override {
        return S_OK;
    }

    winrt::com_ptr<IXamlDiagnostics> m_xamlDiagnostics;
    winrt::com_ptr<IXamlDiagnosticsTestHooks> m_testHooks;
};

[[clang::no_destroy]] winrt::com_ptr<VisualTreeWatcher> g_visualTreeWatcher;
SRWLOCK g_visualTreeWatcherLock = SRWLOCK_INIT;

winrt::com_ptr<VisualTreeWatcher> GetVisualTreeWatcher() {
    AcquireSRWLockShared(&g_visualTreeWatcherLock);
    auto watcher = g_visualTreeWatcher;
    ReleaseSRWLockShared(&g_visualTreeWatcherLock);
    return watcher;
}

winrt::com_ptr<VisualTreeWatcher> ExchangeVisualTreeWatcher(
    winrt::com_ptr<VisualTreeWatcher> watcher) {
    AcquireSRWLockExclusive(&g_visualTreeWatcherLock);
    std::swap(g_visualTreeWatcher, watcher);
    ReleaseSRWLockExclusive(&g_visualTreeWatcherLock);
    return watcher;
}

// {5E1F7C1A-3B4D-4C8E-9A61-2F0B7D9C4E21}
static constexpr CLSID CLSID_SnipPlusTAP = {
    0x5e1f7c1a,
    0x3b4d,
    0x4c8e,
    {0x9a, 0x61, 0x2f, 0x0b, 0x7d, 0x9c, 0x4e, 0x21}};

class SnipPlusTAP
    : public winrt::implements<SnipPlusTAP, IObjectWithSite, winrt::non_agile> {
   public:
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* pUnkSite) override try {
        if (auto previous = ExchangeVisualTreeWatcher(nullptr)) {
            previous->Unadvise();
        }

        m_site.copy_from(pUnkSite);

        if (m_site) {
            // Balance the reference taken by InitializeXamlDiagnosticsEx.
            FreeLibrary(GetCurrentModuleHandle());
            ExchangeVisualTreeWatcher(winrt::make_self<VisualTreeWatcher>(m_site));
        }
        return S_OK;
    } catch (...) {
        HRESULT hr = winrt::to_hresult();
        Wh_Log(L"SetSite error %08X", hr);
        return hr;
    }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid,
                                      void** ppvSite) noexcept override {
        return m_site.as(riid, ppvSite);
    }

   private:
    winrt::com_ptr<IUnknown> m_site;
};

template <class T>
struct SimpleFactory
    : winrt::implements<SimpleFactory<T>, IClassFactory, winrt::non_agile> {
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter,
                                             REFIID riid,
                                             void** ppvObject) override try {
        if (pUnkOuter) {
            return CLASS_E_NOAGGREGATION;
        }
        *ppvObject = nullptr;
        return winrt::make<T>().as(riid, ppvObject);
    } catch (...) {
        return winrt::to_hresult();
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override {
        return S_OK;
    }
};

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdll-attribute-on-redeclaration"

__declspec(dllexport) _Use_decl_annotations_ STDAPI
    DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) try {
    if (rclsid == CLSID_SnipPlusTAP) {
        *ppv = nullptr;
        return winrt::make<SimpleFactory<SnipPlusTAP>>().as(riid, ppv);
    }
    return CLASS_E_CLASSNOTAVAILABLE;
} catch (...) {
    return winrt::to_hresult();
}

__declspec(dllexport) _Use_decl_annotations_ STDAPI DllCanUnloadNow() {
    return winrt::get_module_lock() ? S_FALSE : S_OK;
}

#pragma clang diagnostic pop

using PFN_INITIALIZE_XAML_DIAGNOSTICS_EX = decltype(&InitializeXamlDiagnosticsEx);

std::atomic<bool> g_tapInjected{false};
std::mutex g_tapInjectMutex;
thread_local bool t_injecting = false;

HRESULT InjectTAP() noexcept {
    HMODULE module = GetCurrentModuleHandle();
    if (!module) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    WCHAR location[MAX_PATH];
    switch (GetModuleFileName(module, location, ARRAYSIZE(location))) {
        case 0:
        case ARRAYSIZE(location):
            return HRESULT_FROM_WIN32(GetLastError());
    }

    // Snipping Tool uses system XAML (Windows.UI.Xaml) through XAML islands.
    const HMODULE wux = GetModuleHandle(L"Windows.UI.Xaml.dll");
    if (!wux) {
        return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
    }

    const auto ixde = reinterpret_cast<PFN_INITIALIZE_XAML_DIAGNOSTICS_EX>(
        GetProcAddress(wux, "InitializeXamlDiagnosticsEx"));
    if (!ixde) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    HRESULT hr = E_FAIL;
    for (int i = 0; i < 10000; i++) {
        WCHAR connectionName[256];
        wsprintf(connectionName, L"VisualDiagConnection%d", i + 1);

        hr = ixde(connectionName, GetCurrentProcessId(), L"", location,
                  CLSID_SnipPlusTAP, nullptr);
        if (hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
            break;
        }
    }

    return hr;
}

void TryInjectTAP(PCWSTR reason) {
    // XAML can create windows while connecting; don't re-enter from those.
    if (g_tapInjected || g_unloading || t_injecting) {
        return;
    }

    std::lock_guard lock(g_tapInjectMutex);
    if (g_tapInjected) {
        return;
    }

    t_injecting = true;
    HRESULT hr = InjectTAP();
    t_injecting = false;
    Wh_Log(L"Injecting TAP (%s): %08X", reason, hr);
    if (SUCCEEDED(hr)) {
        g_tapInjected = true;
    }
}

////////////////////////////////////////////////////////////////////////////////
// Timer: everything that must run on the UI thread, outside the tree walk

void OnTimerTick() {
    ThreadState* state = t_state;
    if (!state || g_unloading) {
        return;
    }

    try {
        auto pendingAnchors = std::move(state->pendingAnchors);
        state->pendingAnchors.clear();
        for (auto& anchor : pendingAnchors) {
            auto element = anchor.element.get();
            if (!element) {
                continue;
            }
            bool done = true;
            try {
                switch (anchor.kind) {
                    case AnchorKind::AuxList:
                        done = InjectLens(state, element);
                        break;
                    case AnchorKind::VisualSearch:
                        done = InjectUpload(state, element);
                        break;
                    case AnchorKind::CaptureButton:
                        state->captureButton = winrt::make_weak(element);
                        state->captureVisibleSince = 0;
                        break;
                }
            } catch (...) {
                Wh_Log(L"Inject error %08X", winrt::to_hresult());
            }
            // Items inside the list may not exist yet; try again for ~2s.
            if (!done && ++anchor.attempts < 20) {
                state->pendingAnchors.push_back(anchor);
            }
        }

        // Lens waiting while Quick markup is on: the snip isn't copied until
        // Capture is pressed, so press it once the toolbar is up and the
        // mouse button is released.
        if (g_armedKind == (int)ButtonKind::Lens && !g_autoCaptured) {
            auto capture = state->captureButton.get();
            if (capture && capture.ActualWidth() > 0 &&
                !(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
                ULONGLONG now = GetTickCount64();
                if (!state->captureVisibleSince) {
                    state->captureVisibleSince = now;
                } else if (now - state->captureVisibleSince >= 300 &&
                           !g_autoCaptured.exchange(true)) {
                    Wh_Log(L"Lens: pressing Capture (Quick markup)");
                    InvokeElement(capture);
                }
            }
        }

        if (!state->pendingRelease.empty()) {
            auto pending = std::move(state->pendingRelease);
            state->pendingRelease.clear();
            std::sort(pending.begin(), pending.end());
            pending.erase(std::unique(pending.begin(), pending.end()),
                          pending.end());
            if (auto watcher = GetVisualTreeWatcher()) {
                for (InstanceHandle handle : pending) {
                    watcher->ReleaseHandle(handle);
                }
            }
        }

        // Keep the highlight in step with which button is waiting for a snip.
        int armed = g_armedKind.load();
        bool waiting = armed != 0;
        for (auto& ib : state->buttons) {
            bool shouldBeArmed =
                ib->kind == ButtonKind::Lens && armed == (int)ib->kind;
            if (ib->shownArmed != shouldBeArmed) {
                ApplyArmedLook(*ib, shouldBeArmed);
            }
        }

        std::erase_if(state->buttons,
                      [](const auto& ib) { return !ib->button.get(); });

        if (!waiting && state->pendingAnchors.empty() &&
            state->pendingRelease.empty()) {
            state->timer.Stop();
        }
    } catch (...) {
        Wh_Log(L"OnTimerTick error %08X", winrt::to_hresult());
    }
}

void CleanupCurrentThread() {
    ThreadState* state = t_state;
    if (!state) {
        return;
    }
    t_state = nullptr;

    try {
        if (state->timer) {
            state->timer.Stop();
            state->timer.Tick(state->tickToken);
            state->timer = nullptr;
        }

        // Reverse order, so that grid columns come out in the right order.
        for (auto it = state->buttons.rbegin(); it != state->buttons.rend();
             ++it) {
            try {
                RemoveButton(**it);
            } catch (...) {
                Wh_Log(L"RemoveButton error %08X", winrt::to_hresult());
            }
        }

        if (auto watcher = GetVisualTreeWatcher()) {
            for (InstanceHandle handle : state->pendingRelease) {
                watcher->ReleaseHandle(handle);
            }
        }
    } catch (...) {
        Wh_Log(L"CleanupCurrentThread error %08X", winrt::to_hresult());
    }

    delete state;
}

////////////////////////////////////////////////////////////////////////////////
// Window plumbing

using RunFromWindowThreadProc_t = void(WINAPI*)(PVOID parameter);

bool RunFromWindowThread(HWND hWnd,
                         RunFromWindowThreadProc_t proc,
                         PVOID procParam) {
    static const UINT runFromWindowThreadRegisteredMsg =
        RegisterWindowMessage(L"Windhawk_RunFromWindowThread_" WH_MOD_ID);

    struct RUN_FROM_WINDOW_THREAD_PARAM {
        RunFromWindowThreadProc_t proc;
        PVOID procParam;
    };

    DWORD dwThreadId = GetWindowThreadProcessId(hWnd, nullptr);
    if (dwThreadId == 0) {
        return false;
    }

    if (dwThreadId == GetCurrentThreadId()) {
        proc(procParam);
        return true;
    }

    HHOOK hook = SetWindowsHookEx(
        WH_CALLWNDPROC,
        [](int nCode, WPARAM wParam, LPARAM lParam) -> LRESULT {
            if (nCode == HC_ACTION) {
                const CWPSTRUCT* cwp = (const CWPSTRUCT*)lParam;
                if (cwp->message == runFromWindowThreadRegisteredMsg) {
                    auto* param = (RUN_FROM_WINDOW_THREAD_PARAM*)cwp->lParam;
                    param->proc(param->procParam);
                }
            }
            return CallNextHookEx(nullptr, nCode, wParam, lParam);
        },
        nullptr, dwThreadId);
    if (!hook) {
        return false;
    }

    RUN_FROM_WINDOW_THREAD_PARAM param{proc, procParam};
    SendMessage(hWnd, runFromWindowThreadRegisteredMsg, 0, (LPARAM)&param);
    UnhookWindowsHookEx(hook);
    return true;
}

// One window per thread of this process.
std::vector<HWND> GetOneWindowPerThread(bool xamlOnly) {
    struct Param {
        bool xamlOnly;
        std::vector<HWND> windows;
        std::unordered_set<DWORD> threads;
    } param{xamlOnly};

    EnumWindows(
        [](HWND hWnd, LPARAM lParam) -> BOOL {
            auto& param = *(Param*)lParam;
            DWORD pid = 0;
            DWORD tid = GetWindowThreadProcessId(hWnd, &pid);
            if (pid != GetCurrentProcessId() || param.threads.contains(tid)) {
                return TRUE;
            }
            if (param.xamlOnly) {
                WCHAR className[64];
                if (!GetClassName(hWnd, className, ARRAYSIZE(className)) ||
                    _wcsicmp(className, L"XamlWindow") != 0) {
                    return TRUE;
                }
            }
            param.threads.insert(tid);
            param.windows.push_back(hWnd);
            return TRUE;
        },
        (LPARAM)&param);

    return param.windows;
}

constexpr WCHAR kInputSiteClass[] = L"Windows.UI.Input.InputSite.WindowClass";

bool HasInputSiteChild(HWND hWnd) {
    bool found = false;
    EnumChildWindows(
        hWnd,
        [](HWND child, LPARAM lParam) -> BOOL {
            WCHAR className[64];
            if (GetClassName(child, className, ARRAYSIZE(className)) &&
                _wcsicmp(className, kInputSiteClass) == 0) {
                *(bool*)lParam = true;
                return FALSE;
            }
            return TRUE;
        },
        (LPARAM)&found);
    return found;
}

// Snipping Tool starts a fresh process for each Win+Shift+S. Its XamlWindow
// exists before XAML is up, so wait (off the UI thread) until the island's
// input site appears, then connect from the window's own thread.
DWORD WINAPI InjectPollerThreadProc(LPVOID param) {
    HWND hWnd = (HWND)param;
    for (int i = 0; i < 150 && !g_tapInjected && !g_unloading; i++) {
        if (!IsWindow(hWnd)) {
            break;
        }
        if (GetModuleHandle(L"Windows.UI.Xaml.dll") && HasInputSiteChild(hWnd)) {
            RunFromWindowThread(
                hWnd, [](PVOID) { TryInjectTAP(L"XamlWindow ready"); }, nullptr);
            break;
        }
        Sleep(100);
    }
    FreeLibraryAndExitThread(GetCurrentModuleHandle(), 0);
}

std::atomic<int> g_windowLogCount{0};

void OnWindowCreated(HWND hWnd, PCSTR via) {
    if (!hWnd || g_tapInjected || g_unloading) {
        return;
    }

    WCHAR className[64];
    if (!GetClassName(hWnd, className, ARRAYSIZE(className))) {
        return;
    }

    if (g_windowLogCount++ < 40) {
        Wh_Log(L"Window created via %S: %s", via, className);
    }

    if (_wcsicmp(className, kInputSiteClass) == 0) {
        TryInjectTAP(L"InputSite created");
    } else if (_wcsicmp(className, L"XamlWindow") == 0) {
        HMODULE module = nullptr;
        GetModuleHandleEx(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                          reinterpret_cast<LPCWSTR>(&GetCurrentModuleHandle),
                          &module);
        HANDLE thread =
            CreateThread(nullptr, 0, InjectPollerThreadProc, hWnd, 0, nullptr);
        if (thread) {
            CloseHandle(thread);
        } else if (module) {
            FreeLibrary(module);
        }
    }
}

using CreateWindowExW_t = decltype(&CreateWindowExW);
CreateWindowExW_t CreateWindowExW_Original;
HWND WINAPI CreateWindowExW_Hook(DWORD dwExStyle,
                                 LPCWSTR lpClassName,
                                 LPCWSTR lpWindowName,
                                 DWORD dwStyle,
                                 int X,
                                 int Y,
                                 int nWidth,
                                 int nHeight,
                                 HWND hWndParent,
                                 HMENU hMenu,
                                 HINSTANCE hInstance,
                                 PVOID lpParam) {
    HWND hWnd = CreateWindowExW_Original(dwExStyle, lpClassName, lpWindowName,
                                         dwStyle, X, Y, nWidth, nHeight,
                                         hWndParent, hMenu, hInstance, lpParam);
    OnWindowCreated(hWnd, "CreateWindowExW");
    return hWnd;
}

using CreateWindowInBand_t = HWND(WINAPI*)(DWORD dwExStyle,
                                           LPCWSTR lpClassName,
                                           LPCWSTR lpWindowName,
                                           DWORD dwStyle,
                                           int X,
                                           int Y,
                                           int nWidth,
                                           int nHeight,
                                           HWND hWndParent,
                                           HMENU hMenu,
                                           HINSTANCE hInstance,
                                           PVOID lpParam,
                                           DWORD dwBand);
CreateWindowInBand_t CreateWindowInBand_Original;
HWND WINAPI CreateWindowInBand_Hook(DWORD dwExStyle,
                                    LPCWSTR lpClassName,
                                    LPCWSTR lpWindowName,
                                    DWORD dwStyle,
                                    int X,
                                    int Y,
                                    int nWidth,
                                    int nHeight,
                                    HWND hWndParent,
                                    HMENU hMenu,
                                    HINSTANCE hInstance,
                                    PVOID lpParam,
                                    DWORD dwBand) {
    HWND hWnd = CreateWindowInBand_Original(
        dwExStyle, lpClassName, lpWindowName, dwStyle, X, Y, nWidth, nHeight,
        hWndParent, hMenu, hInstance, lpParam, dwBand);
    OnWindowCreated(hWnd, "CreateWindowInBand");
    return hWnd;
}

using CreateWindowInBandEx_t = HWND(WINAPI*)(DWORD dwExStyle,
                                             LPCWSTR lpClassName,
                                             LPCWSTR lpWindowName,
                                             DWORD dwStyle,
                                             int X,
                                             int Y,
                                             int nWidth,
                                             int nHeight,
                                             HWND hWndParent,
                                             HMENU hMenu,
                                             HINSTANCE hInstance,
                                             PVOID lpParam,
                                             DWORD dwBand,
                                             DWORD dwTypeFlags);
CreateWindowInBandEx_t CreateWindowInBandEx_Original;
HWND WINAPI CreateWindowInBandEx_Hook(DWORD dwExStyle,
                                      LPCWSTR lpClassName,
                                      LPCWSTR lpWindowName,
                                      DWORD dwStyle,
                                      int X,
                                      int Y,
                                      int nWidth,
                                      int nHeight,
                                      HWND hWndParent,
                                      HMENU hMenu,
                                      HINSTANCE hInstance,
                                      PVOID lpParam,
                                      DWORD dwBand,
                                      DWORD dwTypeFlags) {
    HWND hWnd = CreateWindowInBandEx_Original(
        dwExStyle, lpClassName, lpWindowName, dwStyle, X, Y, nWidth, nHeight,
        hWndParent, hMenu, hInstance, lpParam, dwBand, dwTypeFlags);
    OnWindowCreated(hWnd, "CreateWindowInBandEx");
    return hWnd;
}

////////////////////////////////////////////////////////////////////////////////
// Process exit: let the snip's upload finish first

void WaitForPendingWork(PCWSTR reason) {
    if (g_activeWork <= 0) {
        return;
    }
    Wh_Log(L"Process exiting (%s), waiting for %d job(s)", reason,
           g_activeWork.load());
    ULONGLONG start = GetTickCount64();
    while (g_activeWork > 0 && GetTickCount64() - start < 30000) {
        Sleep(50);
    }
}

using RtlExitUserProcess_t = void(NTAPI*)(NTSTATUS);
RtlExitUserProcess_t RtlExitUserProcess_Original;
void NTAPI RtlExitUserProcess_Hook(NTSTATUS status) {
    WaitForPendingWork(L"ExitProcess");
    RtlExitUserProcess_Original(status);
}

using TerminateProcess_t = decltype(&TerminateProcess);
TerminateProcess_t TerminateProcess_Original;
BOOL WINAPI TerminateProcess_Hook(HANDLE hProcess, UINT uExitCode) {
    if (hProcess == GetCurrentProcess() ||
        GetProcessId(hProcess) == GetCurrentProcessId()) {
        WaitForPendingWork(L"TerminateProcess");
    }
    return TerminateProcess_Original(hProcess, uExitCode);
}

////////////////////////////////////////////////////////////////////////////////
// Mod entry points

BOOL Wh_ModInit() {
    Wh_Log(L">");

    LoadSettings();

    WindhawkUtils::SetFunctionHook(CreateWindowExW, CreateWindowExW_Hook,
                                   &CreateWindowExW_Original);

    HMODULE user32Module =
        LoadLibraryEx(L"user32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (user32Module) {
        if (auto p = (CreateWindowInBand_t)GetProcAddress(
                user32Module, "CreateWindowInBand")) {
            WindhawkUtils::SetFunctionHook(p, CreateWindowInBand_Hook,
                                           &CreateWindowInBand_Original);
        }
        if (auto p = (CreateWindowInBandEx_t)GetProcAddress(
                user32Module, "CreateWindowInBandEx")) {
            WindhawkUtils::SetFunctionHook(p, CreateWindowInBandEx_Hook,
                                           &CreateWindowInBandEx_Original);
        }
    }

    if (auto p = (RtlExitUserProcess_t)GetProcAddress(
            GetModuleHandle(L"ntdll.dll"), "RtlExitUserProcess")) {
        WindhawkUtils::SetFunctionHook(p, RtlExitUserProcess_Hook,
                                       &RtlExitUserProcess_Original);
    }
    if (auto p = (TerminateProcess_t)GetProcAddress(
            GetModuleHandle(L"kernelbase.dll"), "TerminateProcess")) {
        WindhawkUtils::SetFunctionHook(p, TerminateProcess_Hook,
                                       &TerminateProcess_Original);
    }

    return TRUE;
}

void Wh_ModAfterInit() {
    Wh_Log(L">");

    // Snipping Tool keeps running in the background, so its editor may
    // already be open when the mod loads.
    if (GetModuleHandle(L"Windows.UI.Xaml.dll")) {
        for (HWND hWnd : GetOneWindowPerThread(true)) {
            RunFromWindowThread(
                hWnd, [](PVOID) { TryInjectTAP(L"existing window"); }, nullptr);
            if (g_tapInjected) {
                break;
            }
        }
    }
}

void Wh_ModUninit() {
    Wh_Log(L">");

    g_unloading = true;
    g_armedKind = 0;

    std::unordered_set<DWORD> threads;
    {
        std::lock_guard lock(g_stateThreadsMutex);
        threads = g_stateThreads;
        g_stateThreads.clear();
    }

    bool unadvised = false;
    for (HWND hWnd : GetOneWindowPerThread(false)) {
        DWORD tid = GetWindowThreadProcessId(hWnd, nullptr);
        if (!threads.contains(tid)) {
            continue;
        }
        RunFromWindowThread(
            hWnd,
            [](PVOID p) {
                bool& unadvised = *(bool*)p;
                if (!unadvised) {
                    // From a UI thread: XAML may be signaling a mutation on it.
                    if (auto watcher = ExchangeVisualTreeWatcher(nullptr)) {
                        watcher->Unadvise();
                    }
                    unadvised = true;
                }
                CleanupCurrentThread();
            },
            &unadvised);
    }

    if (!unadvised) {
        if (auto watcher = ExchangeVisualTreeWatcher(nullptr)) {
            watcher->Unadvise();
        }
    }
}

BOOL Wh_ModSettingsChanged(BOOL* bReload) {
    Wh_Log(L">");
    // Reload, so that buttons are rebuilt with the new settings.
    *bReload = TRUE;
    return TRUE;
}
