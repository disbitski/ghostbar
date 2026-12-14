// GhostbarTAP - the small helper that runs inside Explorer.
//
// The Windows 11 taskbar's frosted look comes from two layers: a blur "accent"
// that DWM draws behind the taskbar windows, and XAML rectangles named
// "BackgroundFill" / "BackgroundStroke" drawn on top. Ghostbar.exe asks
// Windows to load this DLL into Explorer through the XAML diagnostics API (the
// one Visual Studio's live visual tree uses). We hide the two XAML rectangles
// and replace the window accent with a transparent one, tinted to the chosen
// opacity. Nothing on disk or in Explorer's files is modified; restarting
// Explorer undoes everything.
//
// Ghostbar.exe talks to us by posting WM_APP+1 (wParam = opacity 0..100,
// where 100 means "exactly as Windows draws it") to a message-only window of
// class "GhostbarTAP" that we create on the taskbar's UI thread.
//
// Build with build.cmd (needs the MSVC Build Tools and Windows SDK).

#include <windows.h>
#include <unknwn.h>
#include <ocidl.h>
#include <xamlOM.h>
#undef GetCurrentTime // clashes with a XAML method name
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>

#include <cstdio>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <atomic>

using namespace winrt;
namespace wux = winrt::Windows::UI::Xaml;

// {45A55CC3-9FD7-4BCA-B384-8269BF8B9D39}
static const CLSID CLSID_GhostbarTAP =
    { 0x45a55cc3, 0x9fd7, 0x4bca, { 0xb3, 0x84, 0x82, 0x69, 0xbf, 0x8b, 0x9d, 0x39 } };

static const wchar_t kWindowClass[] = L"GhostbarTAP";
static const wchar_t kSettingsKey[] = L"Software\\Ghostbar";
static const UINT WM_SET_OPACITY = WM_APP + 1;
static const UINT WM_PING = WM_APP + 2;   // returns a version number so the exe can tell we are alive
static const LRESULT kTapVersion = 4;

static HMODULE g_module = nullptr;
static bool g_debug = false;
static int g_opacity = 100; // percent; 100 = Windows default

// ---------------------------------------------------------------------------
// Logging. Turned on by HKCU\Software\Ghostbar\Debug = 1 (log goes to
// %LOCALAPPDATA%\Ghostbar\tap.log) or by a file named GhostbarTAP.debug
// next to the DLL (log goes next to the DLL as GhostbarTAP.log).
// ---------------------------------------------------------------------------
static std::wstring g_logPath;

static void Log(const wchar_t* fmt, ...)
{
    if (!g_debug || g_logPath.empty()) return;
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_logPath.c_str(), L"a, ccs=UTF-8") != 0 || !f) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fwprintf(f, L"%02d:%02d:%02d.%03d [t%lu] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentThreadId());
    va_list args; va_start(args, fmt);
    vfwprintf(f, fmt, args);
    va_end(args);
    fputwc(L'\n', f);
    fclose(f);
}

static DWORD ReadDword(const wchar_t* name, DWORD fallback)
{
    DWORD value = 0, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS)
        return value;
    return fallback;
}

static void LoadSettings()
{
    wchar_t dll[MAX_PATH];
    DWORD n = GetModuleFileNameW(g_module, dll, MAX_PATH);
    std::wstring base(dll, n);
    size_t dot = base.find_last_of(L'.');
    if (dot != std::wstring::npos) base.resize(dot);
    if (GetFileAttributesW((base + L".debug").c_str()) != INVALID_FILE_ATTRIBUTES)
    {
        g_debug = true;
        g_logPath = base + L".log";
    }
    else if (ReadDword(L"Debug", 0) != 0)
    {
        wchar_t path[MAX_PATH];
        DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", path, MAX_PATH);
        if (len > 0 && len < MAX_PATH - 40)
        {
            wcscat_s(path, L"\\Ghostbar");
            CreateDirectoryW(path, nullptr);
            wcscat_s(path, L"\\tap.log");
            g_debug = true;
            g_logPath = path;
        }
    }
    bool enabled = ReadDword(L"Enabled", 1) != 0;
    DWORD op = ReadDword(L"Opacity", 0);
    if (op > 100) op = 100;
    g_opacity = enabled ? static_cast<int>(op) : 100;
}

// ---------------------------------------------------------------------------
// Tracked taskbar background elements
// ---------------------------------------------------------------------------
struct Tracked
{
    InstanceHandle handle;
    wux::UIElement element{ nullptr };
    double original = 1.0;
    DWORD thread = 0;
    bool stroke = false;
};

static std::vector<Tracked> g_tracked;                    // touched only on XAML UI threads
static std::unordered_set<InstanceHandle> g_taskbarHandles; // elements inside a Taskbar.* control
static std::unordered_set<InstanceHandle> g_mainBgHandles;  // elements inside the taskbar's own background control
static std::unordered_map<DWORD, HWND> g_windows;        // one message window per UI thread
static CRITICAL_SECTION g_lock;

static void ApplyOne(Tracked& t)
{
    try
    {
        // The accent carries the tint; the XAML layers just get out of the way.
        double v = g_opacity >= 100 ? t.original : 0.0;
        t.element.Opacity(v);
    }
    catch (...) { Log(L"ApplyOne failed"); }
}

static void ApplyAllOnThisThread()
{
    DWORD tid = GetCurrentThreadId();
    EnterCriticalSection(&g_lock);
    std::vector<Tracked*> mine;
    for (auto& t : g_tracked) if (t.thread == tid) mine.push_back(&t);
    LeaveCriticalSection(&g_lock);
    for (auto* t : mine) ApplyOne(*t);
    Log(L"Applied opacity %d%% to %zu element(s)", g_opacity, mine.size());
}

// Window accent. What you actually see as the taskbar's frosted look is the
// blur "accent" DWM draws behind the taskbar windows (the XAML acrylic fill
// above only shows when that blur is there). While the effect is on we set the
// accent to a transparent gradient, tinted with the theme's taskbar colour at
// the chosen opacity: 0% is fully clear. At 100% we ask Explorer to redraw its
// own default look.
//
// Explorer re-applies its own accent at times, e.g. when the taskbar comes back
// after a fullscreen video or when Start opens. To stop that from ever showing,
// we redirect user32's import of win32u!NtUserSetWindowCompositionAttribute
// inside Explorer: every accent request for a taskbar window is swapped for
// ours before it reaches the screen. A slow timer stays as a safety net.
// ---------------------------------------------------------------------------
struct AccentPolicy { int state; int flags; DWORD color; int animationId; };
struct WinCompAttrData { int attrib; void* data; SIZE_T size; };
typedef BOOL(WINAPI* PFN_WCA)(HWND, WinCompAttrData*);
static const int WCA_ACCENT_POLICY = 19;
static const int ACCENT_ENABLE_TRANSPARENTGRADIENT = 2;
static const UINT_PTR kAccentTimer = 1;
static const UINT kAccentTimerMs = 1000;

static PFN_WCA g_realSetWca = nullptr;           // the real win32u entry point
static std::atomic<bool> g_accentActive{ false };
static std::atomic<DWORD> g_accentColor{ 0 };     // 0xAABBGGRR
static std::atomic<long> g_intercepted{ 0 };

static AccentPolicy OurAccent()
{
    return AccentPolicy{ ACCENT_ENABLE_TRANSPARENTGRADIENT, 2, g_accentColor.load(), 0 };
}

static bool IsTaskbarWindow(HWND h)
{
    wchar_t cls[64];
    return GetClassNameW(h, cls, 64) &&
           (wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0);
}

static BOOL WINAPI HookedSetWca(HWND h, WinCompAttrData* d)
{
    if (g_accentActive.load() && d && d->attrib == WCA_ACCENT_POLICY && IsTaskbarWindow(h))
    {
        AccentPolicy ours = OurAccent();
        WinCompAttrData swapped{ WCA_ACCENT_POLICY, &ours, sizeof(ours) };
        long n = ++g_intercepted;
        if (n <= 50 && d->data && d->size >= sizeof(AccentPolicy))
        {
            auto* theirs = static_cast<AccentPolicy*>(d->data);
            Log(L"Intercepted Explorer accent #%ld (state=%d color=0x%08X) on %p", n, theirs->state, theirs->color, h);
        }
        return g_realSetWca(h, &swapped);
    }
    return g_realSetWca(h, d);
}

static void InstallAccentHook()
{
    static bool tried = false;
    if (tried) return;
    tried = true;

    auto base = reinterpret_cast<BYTE*>(GetModuleHandleW(L"user32.dll"));
    if (!base) return;
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return;
    for (auto imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); imp->Name; ++imp)
    {
        if (_stricmp(reinterpret_cast<char*>(base + imp->Name), "win32u.dll") != 0) continue;
        if (!imp->OriginalFirstThunk) continue;
        auto names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->OriginalFirstThunk);
        auto slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots)
        {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto byName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (strcmp(reinterpret_cast<char*>(byName->Name), "NtUserSetWindowCompositionAttribute") != 0) continue;

            g_realSetWca = reinterpret_cast<PFN_WCA>(slots->u1.Function);
            DWORD old;
            if (VirtualProtect(&slots->u1.Function, sizeof(void*), PAGE_READWRITE, &old))
            {
                InterlockedExchangePointer(reinterpret_cast<PVOID*>(&slots->u1.Function),
                                           reinterpret_cast<PVOID>(&HookedSetWca));
                VirtualProtect(&slots->u1.Function, sizeof(void*), old, &old);
                Log(L"Accent intercept installed");
            }
            else Log(L"Accent intercept: VirtualProtect failed (%lu)", GetLastError());
            return;
        }
    }
    Log(L"Accent intercept: import not found");
}

static std::vector<HWND> TaskbarWindows()
{
    std::vector<HWND> list;
    EnumWindows([](HWND h, LPARAM lp) -> BOOL
    {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == GetCurrentProcessId() && IsTaskbarWindow(h))
            reinterpret_cast<std::vector<HWND>*>(lp)->push_back(h);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&list));
    return list;
}

// Taskbar colour for the current theme, as 0x00BBGGRR.
static DWORD ThemeTint()
{
    DWORD light = 0, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light ? 0x00F3F3F3 : 0x00202020;
}

static void ApplyAccent(bool logIt)
{
    InstallAccentHook();
    if (!g_realSetWca)
    {
        // No intercept: fall back to the public API.
        g_realSetWca = reinterpret_cast<PFN_WCA>(GetProcAddress(GetModuleHandleW(L"user32.dll"),
                                                                "SetWindowCompositionAttribute"));
        if (!g_realSetWca) return;
    }
    auto windows = TaskbarWindows();
    if (g_opacity >= 100)
    {
        if (!g_accentActive.exchange(false)) return;
        // Have Explorer redraw its own default (acrylic) look; the intercept
        // now lets its requests through.
        for (HWND h : windows) PostMessageW(h, WM_DWMCOMPOSITIONCHANGED, 1, 0);
        if (logIt) Log(L"Asked Explorer to restore its look on %zu window(s)", windows.size());
        return;
    }
    DWORD alpha = static_cast<DWORD>(g_opacity * 255 / 100);
    g_accentColor = (alpha << 24) | ThemeTint();
    g_accentActive = true;
    AccentPolicy accent = OurAccent();
    for (HWND h : windows)
    {
        WinCompAttrData d{ WCA_ACCENT_POLICY, &accent, sizeof(accent) };
        g_realSetWca(h, &d);
    }
    if (logIt) Log(L"Accent set on %zu window(s), color 0x%08X", windows.size(), accent.color);
}

static void UpdateAccentAndTimer(HWND msgWnd)
{
    ApplyAccent(true);
    if (g_opacity < 100) SetTimer(msgWnd, kAccentTimer, kAccentTimerMs, nullptr);
    else KillTimer(msgWnd, kAccentTimer);
}

static LRESULT CALLBACK TapWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_SET_OPACITY)
    {
        int v = static_cast<int>(wParam);
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        g_opacity = v;
        ApplyAllOnThisThread();
        UpdateAccentAndTimer(hwnd);
        return 1;
    }
    if (msg == WM_TIMER && wParam == kAccentTimer)
    {
        ApplyAccent(false);
        return 0;
    }
    if (msg == WM_PING) return kTapVersion;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void EnsureWindowForThisThread()
{
    DWORD tid = GetCurrentThreadId();
    EnterCriticalSection(&g_lock);
    bool have = g_windows.count(tid) != 0;
    LeaveCriticalSection(&g_lock);
    if (have) return;

    static bool registered = false;
    if (!registered)
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = TapWndProc;
        wc.hInstance = g_module;
        wc.lpszClassName = kWindowClass;
        RegisterClassW(&wc);
        registered = true;
    }
    HWND hwnd = CreateWindowExW(0, kWindowClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_module, nullptr);
    EnterCriticalSection(&g_lock);
    g_windows[tid] = hwnd;
    LeaveCriticalSection(&g_lock);
    Log(L"Message window %p created", hwnd);
    if (hwnd) UpdateAccentAndTimer(hwnd);
}

// ---------------------------------------------------------------------------
// Visual tree watcher
// ---------------------------------------------------------------------------
struct VisualTreeWatcher : implements<VisualTreeWatcher, IVisualTreeServiceCallback2, non_agile>
{
    com_ptr<IXamlDiagnostics> m_diag;

    explicit VisualTreeWatcher(com_ptr<IUnknown> const& site)
    {
        m_diag = site.as<IXamlDiagnostics>();
        // AdviseVisualTreeChange deadlocks if called on the thread that is
        // handing us the site, so do it from a short-lived worker thread.
        AddRef();
        HANDLE th = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD
        {
            auto self = static_cast<VisualTreeWatcher*>(p);
            HRESULT hr = self->m_diag.as<IVisualTreeService3>()->AdviseVisualTreeChange(self);
            Log(L"AdviseVisualTreeChange -> 0x%08X", hr);
            self->Release();
            return 0;
        }, this, 0, nullptr);
        if (th) CloseHandle(th); else Release();
    }

    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation relation, VisualElement element,
                                                 VisualMutationType mutationType) noexcept override
    {
        try
        {
            std::wstring_view type = element.Type ? element.Type : L"";
            std::wstring_view name = element.Name ? element.Name : L"";

            if (mutationType == Add)
            {
                bool inTaskbar = type.rfind(L"Taskbar.", 0) == 0 ||
                                 g_taskbarHandles.count(relation.Parent) != 0;
                if (inTaskbar) g_taskbarHandles.insert(element.Handle);

                if (g_debug && inTaskbar)
                    Log(L"+ %s \"%s\" (h=%llu parent=%llu)", std::wstring(type).c_str(),
                        std::wstring(name).c_str(), element.Handle, relation.Parent);

                // Only the taskbar's own background ("BackgroundControl"), not the
                // look-alike backgrounds of hover flyouts, which must stay readable.
                bool mainBg = (type == L"Taskbar.TaskbarBackground" && name == L"BackgroundControl") ||
                              g_mainBgHandles.count(relation.Parent) != 0;
                if (mainBg) g_mainBgHandles.insert(element.Handle);

                bool fill = name == L"BackgroundFill";
                bool stroke = name == L"BackgroundStroke";
                if (mainBg && (fill || stroke))
                {
                    EnsureWindowForThisThread();
                    Windows::Foundation::IInspectable insp;
                    check_hresult(m_diag->GetIInspectableFromHandle(element.Handle,
                        reinterpret_cast<::IInspectable**>(put_abi(insp))));
                    auto ui = insp.try_as<wux::UIElement>();
                    if (ui)
                    {
                        Tracked t;
                        t.handle = element.Handle;
                        t.element = ui;
                        t.original = ui.Opacity();
                        if (t.original <= 0.0) t.original = 1.0;
                        t.thread = GetCurrentThreadId();
                        t.stroke = stroke;
                        if (g_debug)
                        {
                            std::wstring brush = L"?";
                            if (auto shape = ui.try_as<wux::Shapes::Shape>())
                            {
                                if (stroke && shape.Stroke()) brush = std::wstring(get_class_name(shape.Stroke()));
                                else if (shape.Fill()) brush = std::wstring(get_class_name(shape.Fill()));
                                else brush = L"(none)";
                            }
                            Log(L"Tracking %s, original opacity %.2f, brush %s", stroke ? L"stroke" : L"fill",
                                t.original, brush.c_str());
                            std::wstring chain;
                            wux::DependencyObject cur = ui;
                            for (int i = 0; i < 12 && cur; ++i)
                            {
                                auto fe = cur.try_as<wux::FrameworkElement>();
                                chain += L" < " + std::wstring(get_class_name(cur));
                                if (fe && !fe.Name().empty()) chain += L"#" + std::wstring(fe.Name());
                                cur = wux::Media::VisualTreeHelper::GetParent(cur);
                            }
                            Log(L"  chain:%s", chain.c_str());
                        }
                        EnterCriticalSection(&g_lock);
                        g_tracked.push_back(t);
                        Tracked& added = g_tracked.back();
                        LeaveCriticalSection(&g_lock);
                        ApplyOne(added);
                    }
                }
            }
            else if (mutationType == Remove)
            {
                g_taskbarHandles.erase(element.Handle);
                g_mainBgHandles.erase(element.Handle);
                EnterCriticalSection(&g_lock);
                for (auto it = g_tracked.begin(); it != g_tracked.end();)
                {
                    if (it->handle == element.Handle) it = g_tracked.erase(it);
                    else ++it;
                }
                LeaveCriticalSection(&g_lock);
            }
        }
        catch (...)
        {
            Log(L"OnVisualTreeChange error 0x%08X", to_hresult());
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle, VisualElementState, LPCWSTR) noexcept override
    {
        return S_OK;
    }
};

static com_ptr<VisualTreeWatcher> g_watcher;

// ---------------------------------------------------------------------------
// The TAP object XAML diagnostics creates, and its class factory
// ---------------------------------------------------------------------------
struct Tap : implements<Tap, IObjectWithSite, non_agile>
{
    com_ptr<IUnknown> m_site;

    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* site) noexcept override
    {
        try
        {
            m_site.copy_from(site);
            if (site && !g_watcher)
            {
                LoadSettings();
                Log(L"TAP loaded into pid %lu, opacity %d%%", GetCurrentProcessId(), g_opacity);
                g_watcher = make_self<VisualTreeWatcher>(m_site);
            }
            return S_OK;
        }
        catch (...) { return to_hresult(); }
    }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** ppv) noexcept override
    {
        if (!m_site) { *ppv = nullptr; return E_FAIL; }
        return m_site->QueryInterface(riid, ppv);
    }
};

struct TapFactory : implements<TapFactory, IClassFactory, non_agile>
{
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) noexcept override
    {
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        try { return make<Tap>().as<IUnknown>()->QueryInterface(riid, ppv); }
        catch (...) { return to_hresult(); }
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override { return S_OK; }
};

// ---------------------------------------------------------------------------
// DLL exports (see GhostbarTAP.def)
// ---------------------------------------------------------------------------
STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv)
{
    *ppv = nullptr;
    if (rclsid != CLSID_GhostbarTAP) return CLASS_E_CLASSNOTAVAILABLE;
    try { return make<TapFactory>().as<IUnknown>()->QueryInterface(riid, ppv); }
    catch (...) { return to_hresult(); }
}

// Stay loaded for the life of Explorer: XAML keeps references to our objects.
STDAPI DllCanUnloadNow() { return S_FALSE; }

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_module = inst;
        InitializeCriticalSection(&g_lock);
        DisableThreadLibraryCalls(inst);
    }
    return TRUE;
}
