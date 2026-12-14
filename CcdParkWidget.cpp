// CcdParkWidget — always-on-top indicator of the CCD parking state
// (Ryzen 9 9950X3D / any dual-CCD CPU).
//
// Shows "ALL CORES" (white), "CCD1 PARKED" (green), "CCD0 PARKED" (red), or
// "PERFORMANCE MODE ACTIVE" (red) when the active power plan is not Balanced
// (core parking does not work properly then); texts and settings can be customized in
// %APPDATA%\CcdParkWidget\settings.ini.
// Native Win32, static CRT: nothing to install, no admin rights needed.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define _WIN32_WINNT 0x0A00
#define WINVER 0x0A00

#include <windows.h>
#include <shellapi.h>
#include <algorithm>
namespace Gdiplus { using std::min; using std::max; }
#include <objidl.h>
#include <gdiplus.h>
#include <uxtheme.h>
#include <d2d1.h>
#include <dwrite_3.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <powrprof.h>
#include <winhttp.h>
#include <setupapi.h>
#include <UIAutomation.h>
#include <wrl/client.h>
#include <climits>
#include <cmath>
#include <cwchar>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "powrprof.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

using namespace Gdiplus;
using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------- constants

static const wchar_t* kAppName  = L"CcdParkWidget";
static const wchar_t* kRunKey   = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const UINT     kTimerId  = 1;
// Update checks (AMD chipset driver, AMD / NVIDIA graphics driver).
static const UINT     kUpdateTimerId = 2;
static const UINT     kUpdateFirstMs = 20 * 1000;             // first check 20 s after start
static const UINT     kUpdateEveryMs = 12 * 3600 * 1000;      // then every 12 h
static const UINT     WM_APP_UPDATES = WM_APP + 1;            // check result (worker thread -> window)
// The "AMD Chipset Drivers" package is the same for every AM5 board: the X870E page is used as reference.
static const wchar_t* kDefaultChipsetPage = L"https://www.amd.com/en/support/downloads/drivers.html/chipsets/am5/x870e.html";
// The Adrenalin driver is the same for every recent Radeon RX: the RX 9070 XT page is used as reference.
static const wchar_t* kDefaultRadeonPage =
    L"https://www.amd.com/en/support/downloads/drivers.html/graphics/radeon-rx/radeon-rx-9000-series/amd-radeon-rx-9070-xt.html";
// Official NVIDIA API: latest GeForce Game Ready WHQL driver, Windows 11 64-bit, DCH. The Game Ready driver is
// the same for every GeForce RTX; the RTX 3080 (psid=120, pfid=929) is used as reference.
static const wchar_t* kNvidiaLookup =
    L"https://gfwsl.geforce.com/services_toolkit/services/com/nvidia/services/AjaxDriverService.php"
    L"?func=DriverManualLookup&psid=120&pfid=929&osID=57&languageCode=1033&beta=0&isWHQL=1&dltype=-1&dch=1"
    L"&upCRD=0&qnf=0&sort1=0&numberOfResults=1";
static const wchar_t* kNvidiaDriversPage = L"https://www.nvidia.com/en-us/drivers/";
static const UINT     kPollMs   = 1000;
static const float    kSizesPt[] = { 11.f, 14.f, 20.f };

enum Theme { TH_DEFAULT = 0, TH_WIN10, TH_WIN11, TH_COUNT };
static const wchar_t* kThemeKeys[TH_COUNT]  = { L"Default", L"Windows10", L"Windows11" };      // settings.ini
static const wchar_t* kThemeNames[TH_COUNT] = { L"Default", L"Windows 10", L"Windows 11" };    // menu

enum Align { AL_LEFT = 0, AL_CENTER, AL_RIGHT, AL_COUNT };                      // text inside the widget's box
static const wchar_t* kAlignNames[AL_COUNT] = { L"Left", L"Center", L"Right" }; // settings.ini and menu

enum State { ST_ALL = 0, ST_CCD1, ST_CCD0, ST_PERF, ST_NODATA, ST_COUNT };

struct LabelDef { const wchar_t* key; const wchar_t* defText; BYTE r, g, b; };
static const LabelDef kLabels[ST_COUNT] = {
    { L"AllCores",   L"ALL CORES",   255, 255, 255 },
    { L"Ccd1Parked", L"CCD1 PARKED",  60, 220,  90 },
    { L"Ccd0Parked", L"CCD0 PARKED", 255,  60,  60 },
    { L"PerformanceMode", L"PERFORMANCE MODE ACTIVE", 255, 60, 60 },
    { L"NoData",     L"NO DATA",     160, 160, 160 },
};
static std::wstring g_labelText[ST_COUNT];   // effective texts ([Labels] of settings.ini, or default)
static COLORREF     g_labelColor[ST_COUNT];  // effective colors ([Colors] of settings.ini, or default)

enum Source { SRC_CPUSETS = 0, SRC_PDH = 1 };

enum MenuId {
    ID_CHIPSET = 5,
    ID_GPU = 6,
    ID_RESMON = 7,
    ID_LOCK = 1,
    ID_SIZE0 = 10, ID_SIZE1, ID_SIZE2,
    ID_THEME0 = 15,   // + Theme
    ID_ALIGN0 = 60,   // + Align
    ID_SRC_API = 20, ID_SRC_PDH,
    ID_SETTINGS = 25,
    ID_AUTOSTART = 30,
    ID_DIAG = 40,
    ID_EXIT = 99,
};

// Settings > System > Display > Graphics page.
static const wchar_t* kGraphicsUri = L"ms-settings:display-advancedgraphics";

// ---------------------------------------------------------------- settings

struct Settings {
    int  right = INT_MIN;     // right edge of the box
    int  y = INT_MIN;         // top edge
    int  legacyX = INT_MIN;   // old format (left edge), converted on first start
    bool locked = false;
    int  size = 1;
    int  theme = TH_DEFAULT;
    int  align = AL_CENTER;   // where the text sits in its box (as wide as the longest label)
    int  source = SRC_CPUSETS;
    int  threshold = 75;   // % of a CCD's logical processors that must be parked
    bool chipsetCheck = true;            // check for AMD chipset driver updates
    std::wstring chipsetPage;            // AMD page read and opened by "Chipset update available"
    bool gpuCheck = true;                // check for graphics driver updates (AMD or NVIDIA)
    std::wstring radeonPage;             // AMD page read and opened for a Radeon
    std::wstring hideOver;               // programs whose windows hide the widget (Hyper-V VM window by default)
};

static Settings     g_cfg;
static std::wstring g_iniPath;
static std::wstring g_oldLabelsPath;   // labels.ini of older versions, moved into settings.ini
static FILETIME     g_iniStamp{};      // settings.ini as last read or written by the widget

static bool FileStamp(const std::wstring& path, FILETIME& ft);

static void InitIniPath() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
    std::wstring dir = (n && n < MAX_PATH) ? std::wstring(buf) : std::wstring(L".");
    dir += L"\\CcdParkWidget";
    CreateDirectoryW(dir.c_str(), nullptr);
    g_iniPath = dir + L"\\settings.ini";
    g_oldLabelsPath = dir + L"\\labels.ini";
}

static int IniGet(const wchar_t* key, int def) {
    wchar_t buf[32];
    GetPrivateProfileStringW(L"Widget", key, L"", buf, 32, g_iniPath.c_str());
    return buf[0] ? _wtoi(buf) : def;
}

static void IniSet(const wchar_t* key, int v) {
    wchar_t buf[32];
    swprintf_s(buf, L"%d", v);
    WritePrivateProfileStringW(L"Widget", key, buf, g_iniPath.c_str());
}

static std::wstring IniGetStr(const wchar_t* key, const wchar_t* def) {
    wchar_t buf[1024];
    GetPrivateProfileStringW(L"Widget", key, def, buf, ARRAYSIZE(buf), g_iniPath.c_str());
    return buf;
}

static void LoadSettings() {
    g_cfg.right     = IniGet(L"Right", INT_MIN);
    g_cfg.legacyX   = IniGet(L"X", INT_MIN);
    g_cfg.y         = IniGet(L"Y", INT_MIN);
    g_cfg.locked    = IniGet(L"Locked", 0) != 0;
    g_cfg.size      = std::clamp(IniGet(L"Size", 1), 0, 2);
    const std::wstring theme = IniGetStr(L"Theme", L"Default");
    g_cfg.theme = TH_DEFAULT;
    for (int i = 0; i < TH_COUNT; ++i)
        if (_wcsicmp(theme.c_str(), kThemeKeys[i]) == 0 || _wcsicmp(theme.c_str(), kThemeNames[i]) == 0) g_cfg.theme = i;
    const std::wstring align = IniGetStr(L"TextAlign", L"Center");
    g_cfg.align = AL_CENTER;
    for (int i = 0; i < AL_COUNT; ++i)
        if (_wcsicmp(align.c_str(), kAlignNames[i]) == 0) g_cfg.align = i;
    g_cfg.source    = IniGet(L"Source", SRC_CPUSETS) == SRC_PDH ? SRC_PDH : SRC_CPUSETS;
    g_cfg.threshold = std::clamp(IniGet(L"ParkedThresholdPercent", 75), 1, 100);
    g_cfg.chipsetCheck = IniGet(L"ChipsetCheck", 1) != 0;
    g_cfg.chipsetPage  = IniGetStr(L"ChipsetPage", kDefaultChipsetPage);
    if (_wcsnicmp(g_cfg.chipsetPage.c_str(), L"https://", 8) != 0) g_cfg.chipsetPage = kDefaultChipsetPage;  // https only
    g_cfg.gpuCheck   = IniGet(L"GpuCheck", 1) != 0;
    g_cfg.radeonPage = IniGetStr(L"RadeonPage", kDefaultRadeonPage);
    if (_wcsnicmp(g_cfg.radeonPage.c_str(), L"https://", 8) != 0) g_cfg.radeonPage = kDefaultRadeonPage;
    g_cfg.hideOver   = IniGetStr(L"HideOver", L"vmconnect.exe");   // empty = never hide
}

static void SaveSettings() {
    if (g_cfg.right != INT_MIN) {
        IniSet(L"Right", g_cfg.right);
        WritePrivateProfileStringW(L"Widget", L"X", nullptr, g_iniPath.c_str());  // removes the old key
    }
    if (g_cfg.y != INT_MIN) IniSet(L"Y", g_cfg.y);
    IniSet(L"Locked", g_cfg.locked ? 1 : 0);
    IniSet(L"Size", g_cfg.size);
    WritePrivateProfileStringW(L"Widget", L"Theme", kThemeKeys[g_cfg.theme], g_iniPath.c_str());
    WritePrivateProfileStringW(L"Widget", L"TextAlign", kAlignNames[g_cfg.align], g_iniPath.c_str());
    IniSet(L"Source", g_cfg.source);
    IniSet(L"ParkedThresholdPercent", g_cfg.threshold);
    IniSet(L"ChipsetCheck", g_cfg.chipsetCheck ? 1 : 0);
    WritePrivateProfileStringW(L"Widget", L"ChipsetPage", g_cfg.chipsetPage.c_str(), g_iniPath.c_str());
    IniSet(L"GpuCheck", g_cfg.gpuCheck ? 1 : 0);
    WritePrivateProfileStringW(L"Widget", L"RadeonPage", g_cfg.radeonPage.c_str(), g_iniPath.c_str());
    WritePrivateProfileStringW(L"Widget", L"HideOver", g_cfg.hideOver.c_str(), g_iniPath.c_str());
    FileStamp(g_iniPath, g_iniStamp);  // our own write must not trigger a reload
}

// ---------------------------------------------------------------- settings.ini file (also edited by hand)

static bool FileStamp(const std::wstring& path, FILETIME& ft) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) return false;
    ft = a.ftLastWriteTime;
    return true;
}

static std::wstring Trim(const std::wstring& s) {
    size_t b = s.find_first_not_of(L" \t\r\n"), e = s.find_last_not_of(L" \t\r\n");
    return b == std::wstring::npos ? std::wstring() : s.substr(b, e - b + 1);
}

// Reads a UTF-8 (with or without BOM), UTF-16 LE (BOM) or ANSI text file.
static std::wstring ReadTextFile(const std::wstring& path, bool* utf16 = nullptr) {
    if (utf16) *utf16 = false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return L"";
    std::string raw;
    LARGE_INTEGER sz{};
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0 && sz.QuadPart < 64 * 1024) {
        raw.resize((size_t)sz.QuadPart);
        DWORD rd = 0;
        if (!ReadFile(f, &raw[0], (DWORD)raw.size(), &rd, nullptr)) rd = 0;
        raw.resize(rd);
    }
    CloseHandle(f);

    if (raw.size() >= 2 && (BYTE)raw[0] == 0xFF && (BYTE)raw[1] == 0xFE) {
        if (utf16) *utf16 = true;
        return std::wstring((const wchar_t*)(raw.data() + 2), (raw.size() - 2) / sizeof(wchar_t));
    }
    size_t skip = (raw.size() >= 3 && raw.compare(0, 3, "\xEF\xBB\xBF") == 0) ? 3 : 0;
    const char* p = raw.data() + skip;
    int n = (int)(raw.size() - skip);
    if (n <= 0) return L"";
    UINT cp = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    int wn = MultiByteToWideChar(cp, flags, p, n, nullptr, 0);
    if (wn <= 0) {
        cp = CP_ACP;
        flags = 0;
        wn = MultiByteToWideChar(cp, flags, p, n, nullptr, 0);
    }
    if (wn <= 0) return L"";
    std::wstring w(wn, L'\0');
    MultiByteToWideChar(cp, flags, p, n, &w[0], wn);
    return w;
}

// One file for everything: [Widget] settings and [Labels] texts. The Windows profile API used to read it handles
// non-ASCII text (labels) only in UTF-16, so the file is kept in UTF-16 LE: Notepad keeps that encoding, and a
// file saved as UTF-8 or ANSI is converted back, content unchanged. Saved by hand, it is applied live.

static const wchar_t kIniSignature[] = L"; CcdParkWidget settings.";   // first line of the help header
static const wchar_t kIniHeader[] =
    L"; CcdParkWidget settings. Save this file: the widget applies the changes within a second.\r\n"
    L";\r\n"
    L"; [Labels]      text shown for each state. Empty = default text. Use \"quotes\" to keep leading/trailing spaces.\r\n"
    L"; [Colors]      text color for each state, as #RRGGBB (red, green, blue). Empty = default color.\r\n"
    L"; HideOver      programs the widget hides behind when their window covers it, separated by ;\r\n"
    L";               e.g. vmconnect.exe;mstsc.exe for Hyper-V and Remote Desktop. Empty = never hide.\r\n"
    L"; ChipsetCheck, GpuCheck    0 turns the driver update checks off.\r\n"
    L"; Theme         Default, Windows10 or Windows11. The two Windows themes copy the font of the taskbar clock\r\n"
    L";               (no outline), and their white (#FFFFFF) turns black on a light taskbar.\r\n"
    L"; TextAlign     Left, Center (default) or Right: where the text sits in the widget, which is as wide as\r\n"
    L";               its longest label.\r\n"
    L"; Size          0 small, 1 medium, 2 large.\r\n";

static bool IsEmptyFile(const std::wstring& path) {   // empty or byte-order mark only
    WIN32_FILE_ATTRIBUTE_DATA a;
    return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) && a.nFileSizeHigh == 0 && a.nFileSizeLow <= 3;
}

// Written next to the file, then swapped in: an interrupted write never leaves half a file.
static bool WriteUtf16File(const std::wstring& path, const std::wstring& text) {
    const std::wstring tmp = path + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    const wchar_t bom = 0xFEFF;
    DWORD w = 0;
    BOOL ok = WriteFile(f, &bom, sizeof(bom), &w, nullptr) &&
              WriteFile(f, text.data(), (DWORD)(text.size() * sizeof(wchar_t)), &w, nullptr);
    CloseHandle(f);
    if (ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileW(tmp.c_str());
    return false;
}

// Creates settings.ini (with its help header) if it is missing or empty; converts it to UTF-16 LE if needed.
// The help header is ours: added to a file that has none, and brought up to date when a newer version adds to it.
static void PrepareIniFile() {
    if (GetFileAttributesW(g_iniPath.c_str()) == INVALID_FILE_ATTRIBUTES || IsEmptyFile(g_iniPath)) {
        WriteUtf16File(g_iniPath, std::wstring(kIniHeader) + L"\r\n[Widget]\r\n\r\n[Labels]\r\n\r\n[Colors]\r\n");
        return;
    }
    bool utf16 = false;
    const std::wstring text = ReadTextFile(g_iniPath, &utf16);
    if (text.empty()) return;                                   // unreadable right now
    std::wstring fixed = text;
    if (fixed.rfind(kIniSignature, 0) == 0) {                   // our header: the leading ';' lines
        size_t end = 0;
        while (end < fixed.size() && fixed[end] == L';') {
            const size_t eol = fixed.find(L'\n', end);
            end = eol == std::wstring::npos ? fixed.size() : eol + 1;
        }
        fixed = kIniHeader + fixed.substr(end);
    } else if (fixed[0] != L';') {                               // older file without a header
        fixed = std::wstring(kIniHeader) + L"\r\n" + fixed;
    }
    if (!utf16 || fixed != text) WriteUtf16File(g_iniPath, fixed);
}

// Older versions kept the labels in labels.ini: they are copied once into [Labels], then labels.ini is renamed
// labels.ini.old.
static void MigrateOldLabels() {
    if (GetFileAttributesW(g_oldLabelsPath.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    wchar_t keys[8];
    if (GetPrivateProfileStringW(L"Labels", nullptr, L"", keys, ARRAYSIZE(keys), g_iniPath.c_str()) > 0) return;
    const std::wstring text = ReadTextFile(g_oldLabelsPath);
    if (text.empty()) return;
    for (size_t pos = 0; pos < text.size();) {
        size_t eol = text.find_first_of(L"\r\n", pos);
        if (eol == std::wstring::npos) eol = text.size();
        const std::wstring line = Trim(text.substr(pos, eol - pos));
        pos = eol + 1;
        const size_t eq = line.find(L'=');
        if (line.empty() || line[0] == L';' || line[0] == L'#' || line[0] == L'[' || eq == std::wstring::npos) continue;
        const std::wstring key = Trim(line.substr(0, eq));
        const std::wstring val = Trim(line.substr(eq + 1));   // "quotes" kept: the profile API removes them
        for (int i = 0; i < ST_COUNT; ++i)
            if (_wcsicmp(key.c_str(), kLabels[i].key) == 0)
                WritePrivateProfileStringW(L"Labels", kLabels[i].key, val.c_str(), g_iniPath.c_str());
    }
    MoveFileExW(g_oldLabelsPath.c_str(), (g_oldLabelsPath + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
}

// Missing keys are added with their default text, so every label is visible and editable.
static void LoadLabels() {
    for (int i = 0; i < ST_COUNT; ++i) {
        wchar_t buf[256];
        GetPrivateProfileStringW(L"Labels", kLabels[i].key, L"\x01", buf, ARRAYSIZE(buf), g_iniPath.c_str());
        std::wstring v = buf;
        if (v == L"\x01") {   // key missing (an empty value means the default text and stays empty)
            WritePrivateProfileStringW(L"Labels", kLabels[i].key, kLabels[i].defText, g_iniPath.c_str());
            v.clear();
        }
        if (v.size() > 64) v.resize(64);
        g_labelText[i] = v.empty() ? kLabels[i].defText : v;
    }
}

// "#RRGGBB" (the # is optional) -> color. false if the value is not such a color.
static bool ParseColor(const std::wstring& s, COLORREF& out) {
    std::wstring v = Trim(s);
    if (!v.empty() && v[0] == L'#') v.erase(0, 1);
    if (v.size() != 6 || v.find_first_not_of(L"0123456789abcdefABCDEF") != std::wstring::npos) return false;
    const unsigned long n = wcstoul(v.c_str(), nullptr, 16);
    out = RGB((n >> 16) & 0xFF, (n >> 8) & 0xFF, n & 0xFF);
    return true;
}

// [Colors]: missing keys are added with the default color. An empty or invalid value means the default color.
static void LoadColors() {
    for (int i = 0; i < ST_COUNT; ++i) {
        const LabelDef& d = kLabels[i];
        wchar_t buf[64];
        GetPrivateProfileStringW(L"Colors", d.key, L"\x01", buf, ARRAYSIZE(buf), g_iniPath.c_str());
        if (wcscmp(buf, L"\x01") == 0) {
            wchar_t hex[8];
            swprintf_s(hex, L"#%02X%02X%02X", d.r, d.g, d.b);
            WritePrivateProfileStringW(L"Colors", d.key, hex, g_iniPath.c_str());
        }
        if (!ParseColor(buf, g_labelColor[i])) g_labelColor[i] = RGB(d.r, d.g, d.b);
    }
}

// Reads settings.ini: at start, and again whenever the file is saved by hand.
static void LoadConfig() {
    PrepareIniFile();
    MigrateOldLabels();
    LoadSettings();
    LoadLabels();
    LoadColors();
    FileStamp(g_iniPath, g_iniStamp);   // our own writes above must not trigger a reload
}

// true if settings.ini changed since the widget last read or wrote it (checked on every tick).
static bool ConfigChanged() {
    FILETIME ft{};
    return FileStamp(g_iniPath, ft) && CompareFileTime(&ft, &g_iniStamp) != 0;
}

// ---------------------------------------------------------------- start with Windows (HKCU, no admin)

static std::wstring ExePath() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(nullptr, buf, ARRAYSIZE(buf));
    return std::wstring(buf, n);
}

static bool IsAutostart() {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return false;
    LSTATUS s = RegQueryValueExW(k, kAppName, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(k);
    return s == ERROR_SUCCESS;
}

static void SetAutostart(bool on) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    if (on) {
        std::wstring v = L"\"" + ExePath() + L"\"";
        RegSetValueExW(k, kAppName, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, kAppName);
    }
    RegCloseKey(k);
}

// ---------------------------------------------------------------- power plan
//
// 9950X3D core parking is only reliable with the Windows "Balanced" plan: any other active plan
// (High performance, Ultimate, Power saver, or even a custom copy of Balanced) triggers
// "PERFORMANCE MODE ACTIVE". Balanced is recognized by its fixed GUID (language independent).
// The plan "personality" (saver / balanced / performance) is only read for diagnostics.

static const GUID kNoSubgroupGuid   = { 0xfea3413e, 0x7e05, 0x4911, { 0x9a, 0x71, 0x70, 0x03, 0x31, 0xf1, 0xc2, 0x94 } };
static const GUID kPersonalityGuid  = { 0x245d8541, 0x3943, 0x4422, { 0xb0, 0x25, 0x13, 0xa7, 0x84, 0xf6, 0x79, 0xb7 } };
static const GUID kPersonaSaver     = { 0xa1841308, 0x3541, 0x4fab, { 0xbc, 0x81, 0xf7, 0x15, 0x56, 0xf2, 0x0b, 0x4a } };
static const GUID kPersonaPerf      = { 0x8c5e7fda, 0xe8bf, 0x4a96, { 0x9a, 0x85, 0xa6, 0xe2, 0x3a, 0x8c, 0x63, 0x5c } };
static const GUID kPersonaBalanced  = { 0x381b4222, 0xf694, 0x41f0, { 0x96, 0x85, 0xff, 0x5b, 0xb2, 0x60, 0xdf, 0x2e } };
static const GUID& kBalancedScheme  = kPersonaBalanced;   // the built-in Balanced plan has the same GUID as its personality
// Windows 11 "Power mode" (Settings > System > Power), shown in the diagnostics.
static const GUID kOverlayBestPerf  = { 0xded574b5, 0x45a0, 0x4f42, { 0x87, 0x37, 0x46, 0x34, 0x5c, 0x09, 0xc2, 0x38 } };
static const GUID kOverlayBestEff   = { 0x961cc777, 0x2547, 0x4f9d, { 0x81, 0x74, 0x7d, 0x86, 0x18, 0x1b, 0x8a, 0x7a } };

enum PlanKind { PLAN_UNKNOWN, PLAN_SAVER, PLAN_BALANCED, PLAN_PERFORMANCE };

struct PowerInfo {
    bool     ok = false;
    GUID     scheme{};
    PlanKind kind = PLAN_UNKNOWN;
    bool     balanced = false;   // the active plan is exactly the Windows Balanced plan
};

static PowerInfo ReadPowerPlan() {
    PowerInfo p;
    GUID* active = nullptr;
    if (PowerGetActiveScheme(nullptr, &active) != ERROR_SUCCESS || !active) return p;
    p.scheme = *active;
    LocalFree(active);

    GUID persona = p.scheme;  // fallback: built-in plans have their own GUID as personality
    GUID buf{};
    DWORD size = sizeof(buf);
    ULONG type = 0;
    if (PowerReadACValue(nullptr, &p.scheme, &kNoSubgroupGuid, &kPersonalityGuid, &type, (UCHAR*)&buf, &size) == ERROR_SUCCESS &&
        size == sizeof(GUID))
        persona = buf;

    if (IsEqualGUID(persona, kPersonaPerf))          p.kind = PLAN_PERFORMANCE;
    else if (IsEqualGUID(persona, kPersonaBalanced)) p.kind = PLAN_BALANCED;
    else if (IsEqualGUID(persona, kPersonaSaver))    p.kind = PLAN_SAVER;
    p.balanced = IsEqualGUID(p.scheme, kBalancedScheme) != 0;
    p.ok = true;
    return p;
}

static std::wstring GuidText(const GUID& g) {
    wchar_t b[64];
    swprintf_s(b, L"%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", g.Data1, g.Data2, g.Data3, g.Data4[0], g.Data4[1],
               g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    return b;
}

static std::wstring PlanName(const GUID& scheme) {
    DWORD size = 0;
    if (PowerReadFriendlyName(nullptr, &scheme, nullptr, nullptr, nullptr, &size) != ERROR_SUCCESS || size < sizeof(wchar_t))
        return GuidText(scheme);
    std::vector<BYTE> buf(size);
    if (PowerReadFriendlyName(nullptr, &scheme, nullptr, nullptr, buf.data(), &size) != ERROR_SUCCESS) return GuidText(scheme);
    return std::wstring((const wchar_t*)buf.data());
}

static std::wstring PowerModeText() {
    typedef DWORD(WINAPI * OverlayFn)(GUID*);
    auto fn = (OverlayFn)GetProcAddress(GetModuleHandleW(L"powrprof.dll"), "PowerGetEffectiveOverlayScheme");
    GUID o{};
    if (!fn || fn(&o) != ERROR_SUCCESS) return L"n/a";
    if (IsEqualGUID(o, GUID_NULL))        return L"Balanced";
    if (IsEqualGUID(o, kOverlayBestPerf)) return L"Best performance";
    if (IsEqualGUID(o, kOverlayBestEff))  return L"Best power efficiency";
    return GuidText(o);
}

// ---------------------------------------------------------------- parking detection

struct LpInfo {
    WORD group;
    BYTE index;       // index of the logical processor in its group
    BYTE llc;         // last-level cache id (L3 = one CCD)
    bool parkedApi;   // Parked flag from GetSystemCpuSetInformation
    int  parkedPdh;   // "Parking Status" counter: 1, 0 or -1 (unknown)
};

struct Snapshot {
    bool ok = false;
    bool pdhOk = false;
    bool splitByLlc = false;
    std::vector<LpInfo> lps;       // sorted by (group, index)
    std::vector<int>    ccd[2];    // indexes into lps
    int  parkedApi[2] = { 0, 0 };
    int  parkedPdh[2] = { 0, 0 };
    PowerInfo power;
    State state = ST_NODATA;
};

static std::vector<BYTE> g_cpuSetBuf;

static bool ReadCpuSets(std::vector<LpInfo>& out) {
    out.clear();
    HANDLE proc = GetCurrentProcess();
    ULONG len = 0;
    if (!GetSystemCpuSetInformation(nullptr, 0, &len, proc, 0) && GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        return false;
    if (len == 0) return false;
    g_cpuSetBuf.resize(len);
    if (!GetSystemCpuSetInformation((PSYSTEM_CPU_SET_INFORMATION)g_cpuSetBuf.data(), len, &len, proc, 0))
        return false;

    for (ULONG off = 0; off + sizeof(DWORD) * 2 <= len;) {
        auto* p = (PSYSTEM_CPU_SET_INFORMATION)(g_cpuSetBuf.data() + off);
        if (p->Size == 0) break;
        if (p->Type == CpuSetInformation) {
            LpInfo lp{};
            lp.group     = p->CpuSet.Group;
            lp.index     = p->CpuSet.LogicalProcessorIndex;
            lp.llc       = p->CpuSet.LastLevelCacheIndex;
            lp.parkedApi = p->CpuSet.Parked != 0;
            lp.parkedPdh = -1;
            out.push_back(lp);
        }
        off += p->Size;
    }
    std::sort(out.begin(), out.end(), [](const LpInfo& a, const LpInfo& b) {
        return a.group != b.group ? a.group < b.group : a.index < b.index;
    });
    return !out.empty();
}

// "\Processor Information(*)\Parking Status" counter — English name, independent of the Windows language.
// pdh.dll is delay-loaded: it is never loaded if this source is not used.
static PDH_HQUERY   g_pdhQuery   = nullptr;
static PDH_HCOUNTER g_pdhCounter = nullptr;
static bool         g_pdhBroken  = false;

static bool ReadPdh(std::map<int, int>& out) {
    out.clear();
    if (!g_pdhQuery) {
        if (g_pdhBroken) return false;
        if (PdhOpenQueryW(nullptr, 0, &g_pdhQuery) != ERROR_SUCCESS) { g_pdhQuery = nullptr; g_pdhBroken = true; return false; }
        if (PdhAddEnglishCounterW(g_pdhQuery, L"\\Processor Information(*)\\Parking Status", 0, &g_pdhCounter) != ERROR_SUCCESS) {
            PdhCloseQuery(g_pdhQuery);
            g_pdhQuery = nullptr;
            g_pdhBroken = true;
            return false;
        }
    }
    if (PdhCollectQueryData(g_pdhQuery) != ERROR_SUCCESS) return false;

    DWORD size = 0, count = 0;
    if (PdhGetFormattedCounterArrayW(g_pdhCounter, PDH_FMT_LONG, &size, &count, nullptr) != PDH_MORE_DATA) return false;
    std::vector<BYTE> buf(size);
    auto* items = (PPDH_FMT_COUNTERVALUE_ITEM_W)buf.data();
    if (PdhGetFormattedCounterArrayW(g_pdhCounter, PDH_FMT_LONG, &size, &count, items) != ERROR_SUCCESS) return false;

    for (DWORD i = 0; i < count; ++i) {
        const wchar_t* name = items[i].szName;
        if (!name || wcsstr(name, L"_Total")) continue;
        int g = 0, x = 0;
        if (swscanf_s(name, L"%d,%d", &g, &x) != 2) continue;
        DWORD st = items[i].FmtValue.CStatus;
        if (st != PDH_CSTATUS_VALID_DATA && st != PDH_CSTATUS_NEW_DATA) continue;
        out[(g << 8) | x] = items[i].FmtValue.longValue != 0 ? 1 : 0;
    }
    return !out.empty();
}

static void BuildTopology(Snapshot& s) {
    // One CCD = one L3 cache. Logical processors are grouped by (group, LLC), then the groups are
    // ordered by their lowest processor number: the first one is CCD0.
    std::map<std::pair<WORD, BYTE>, std::vector<int>> groups;
    for (int i = 0; i < (int)s.lps.size(); ++i)
        groups[{ s.lps[i].group, s.lps[i].llc }].push_back(i);

    std::vector<std::vector<int>> list;
    for (auto& kv : groups) list.push_back(kv.second);
    std::sort(list.begin(), list.end(), [](const std::vector<int>& a, const std::vector<int>& b) { return a[0] < b[0]; });

    if (list.size() >= 2) {
        s.ccd[0] = list[0];
        s.ccd[1] = list[1];
        s.splitByLlc = true;
    } else {
        // A single visible L3 (VM, hidden topology): lower half = CCD0, upper half = CCD1.
        int n = (int)s.lps.size(), half = n / 2;
        for (int i = 0; i < n; ++i) s.ccd[i < half ? 0 : 1].push_back(i);
        s.splitByLlc = false;
    }
}

static void ComputeParking(Snapshot& s, bool wantPdh) {
    if (!ReadCpuSets(s.lps)) return;   // ok = false -> NO DATA

    if (wantPdh) {
        std::map<int, int> pm;
        if (ReadPdh(pm)) {
            s.pdhOk = true;
            for (auto& lp : s.lps) {
                auto it = pm.find((lp.group << 8) | lp.index);
                lp.parkedPdh = it == pm.end() ? -1 : it->second;
            }
        }
    }

    BuildTopology(s);
    for (int c = 0; c < 2; ++c)
        for (int i : s.ccd[c]) {
            if (s.lps[i].parkedApi) ++s.parkedApi[c];
            if (s.lps[i].parkedPdh == 1) ++s.parkedPdh[c];
        }

    s.ok = true;
    const bool usePdh = g_cfg.source == SRC_PDH;
    if (usePdh && !s.pdhOk) { s.state = ST_NODATA; return; }

    const int* parked = usePdh ? s.parkedPdh : s.parkedApi;
    auto isParked = [&](int c) {
        int n = (int)s.ccd[c].size();
        return n > 0 && parked[c] * 100 >= g_cfg.threshold * n;
    };
    bool p0 = isParked(0), p1 = isParked(1);
    if (p0 && p1)  // should not happen: keep the most parked one
        s.state = (parked[0] * (int)s.ccd[1].size() >= parked[1] * (int)s.ccd[0].size()) ? ST_CCD0 : ST_CCD1;
    else if (p0)
        s.state = ST_CCD0;
    else if (p1)
        s.state = ST_CCD1;
    else
        s.state = ST_ALL;
}

static Snapshot TakeSnapshot(bool wantPdh) {
    Snapshot s;
    ComputeParking(s, wantPdh);
    // Any plan other than Balanced: parking will not work properly, this state takes precedence.
    s.power = ReadPowerPlan();
    if (s.power.ok && !s.power.balanced) s.state = ST_PERF;
    return s;
}

// ---------------------------------------------------------------- Settings > System > Display > Graphics
//
// There is no ms-settings link to a given section of the page: once the page is open, the
// "Custom settings for applications" section is found through UI Automation and scrolled to the top
// of the view. We look for AutomationIds (independent of the Windows language) of elements living in
// that section, then walk up to the direct child of the page's ScrollViewer.

static volatile LONG g_scrollJob = 0;   // 1 while a scroll is in progress

static const wchar_t* kCustomSectionIds[] = {
    L"SystemSettings_AdvancedGraphics_AppListSearchFilter_DisplayStringValue",
    L"SystemSettings_AdvancedGraphics_SelectClassicApp_Button",
    L"SystemSettings_AdvancedGraphics_AddUWPApp_Button",
    L"SystemSettings_AdvancedGraphics_AppList_ListView",
};

static BOOL CALLBACK CollectFrames(HWND h, LPARAM lp) {
    wchar_t cls[64];
    if (IsWindowVisible(h) && GetClassNameW(h, cls, 64) && wcscmp(cls, L"ApplicationFrameWindow") == 0)
        ((std::vector<HWND>*)lp)->push_back(h);
    return TRUE;
}

static ComPtr<IUIAutomationScrollPattern> GetScroll(IUIAutomationElement* e) {
    ComPtr<IUIAutomationScrollPattern> sp;
    if (e) e->GetCurrentPatternAs(UIA_ScrollPatternId, IID_PPV_ARGS(&sp));
    return sp;
}

// Waits for the scroll position to settle (XAML ScrollViewers animate scrolling).
static void WaitScrollSettled(IUIAutomationScrollPattern* sp) {
    double last = -2;
    for (int i = 0; i < 15; ++i) {
        Sleep(80);
        double pct = -1;
        if (FAILED(sp->get_CurrentVerticalScrollPercent(&pct))) return;
        if (pct == last) return;
        last = pct;
    }
}

enum AlignResult {
    ALIGN_NOT_FOUND,   // page not shown (yet)
    ALIGN_PENDING,     // page shown but not scrollable (yet): the app list is loading
    ALIGN_MOVED,       // just scrolled
    ALIGN_DONE,        // section already at the top of the view
};

// One pass: finds the section again (the page can be rebuilt while loading), brings it into view
// if needed, then aligns it with the top of the scrolling area.
static AlignResult AlignCustomSection(IUIAutomation* uia, IUIAutomationCondition* anyId) {
    ComPtr<IUIAutomationElement> anchor;
    std::vector<HWND> frames;
    EnumWindows(CollectFrames, (LPARAM)&frames);
    for (HWND h : frames) {
        ComPtr<IUIAutomationElement> win;
        if (FAILED(uia->ElementFromHandle(h, &win)) || !win) continue;
        if (SUCCEEDED(win->FindFirst(TreeScope_Descendants, anyId, &anchor)) && anchor) break;
        anchor.Reset();
    }
    if (!anchor) return ALIGN_NOT_FOUND;

    // Walk up to the first scrollable ancestor: the element just below it is the section.
    ComPtr<IUIAutomationTreeWalker> walker;
    if (FAILED(uia->get_RawViewWalker(&walker)) || !walker) return ALIGN_DONE;
    ComPtr<IUIAutomationElement> section = anchor, scroller;
    for (int depth = 0; depth < 15; ++depth) {
        ComPtr<IUIAutomationElement> parent;
        if (FAILED(walker->GetParentElement(section.Get(), &parent)) || !parent) break;
        if (GetScroll(parent.Get())) { scroller = parent; break; }
        section = parent;
    }
    ComPtr<IUIAutomationScrollPattern> sp = GetScroll(scroller.Get());
    if (!sp) return ALIGN_DONE;   // unexpected structure: leave the page as it is

    double view = 100, pct = -1;
    RECT vr{}, gr{};
    sp->get_CurrentVerticalViewSize(&view);
    sp->get_CurrentVerticalScrollPercent(&pct);
    scroller->get_CurrentBoundingRectangle(&vr);
    section->get_CurrentBoundingRectangle(&gr);
    if (view <= 0 || view >= 100 || pct < 0 || vr.bottom <= vr.top) return ALIGN_PENDING;  // nothing to scroll (yet)

    if (gr.bottom <= gr.top || gr.top < vr.top || gr.top >= vr.bottom) {
        // Section out of view (empty rectangle): bring it into view first.
        ComPtr<IUIAutomationScrollItemPattern> si;
        if (SUCCEEDED(section->GetCurrentPatternAs(UIA_ScrollItemPatternId, IID_PPV_ARGS(&si))) && si) {
            si->ScrollIntoView();
            WaitScrollSettled(sp.Get());
            sp->get_CurrentVerticalScrollPercent(&pct);
            section->get_CurrentBoundingRectangle(&gr);
        }
        if (gr.bottom <= gr.top) return ALIGN_MOVED;  // try again on the next pass
    }

    const double vh = vr.bottom - vr.top;
    const double maxOff = vh * 100.0 / view - vh;          // content height - visible height
    if (maxOff <= 0) return ALIGN_DONE;
    const double margin = 12.0 * GetDpiForSystem() / 96.0;
    const double cur = pct / 100.0 * maxOff;
    const double target = std::clamp(cur + (gr.top - vr.top) - margin, 0.0, maxOff);
    if (std::fabs(target - cur) < 4.0) return ALIGN_DONE;  // already in place
    sp->SetScrollPercent(-1.0 /* UIA_ScrollPatternNoScroll */, target / maxOff * 100.0);
    WaitScrollSettled(sp.Get());
    return ALIGN_MOVED;
}

static void ScrollToCustomSettings(IUIAutomation* uia) {
    std::vector<ComPtr<IUIAutomationCondition>> conds;
    std::vector<IUIAutomationCondition*> raw;
    for (const wchar_t* id : kCustomSectionIds) {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_BSTR;
        v.bstrVal = SysAllocString(id);
        ComPtr<IUIAutomationCondition> c;
        if (SUCCEEDED(uia->CreatePropertyCondition(UIA_AutomationIdPropertyId, v, &c))) {
            conds.push_back(c);
            raw.push_back(c.Get());
        }
        VariantClear(&v);
    }
    ComPtr<IUIAutomationCondition> anyId;
    if (raw.empty() || FAILED(uia->CreateOrConditionFromNativeArray(raw.data(), (int)raw.size(), &anyId))) return;

    // Cold start: the page appears, then the app list fills in (the page becomes scrollable later,
    // and may jump back to the top). Keep realigning until everything is stable.
    const ULONGLONG start = GetTickCount64();
    bool found = false;
    int stable = 0;
    while (GetTickCount64() - start < 12000) {
        Sleep(found ? 400 : 250);
        AlignResult r = AlignCustomSection(uia, anyId.Get());
        if (r == ALIGN_NOT_FOUND) {
            if (found) return;  // the user left the page or closed Settings
            continue;
        }
        if (!found) {
            found = true;
            stable = 0;
            continue;  // let the layout start before counting
        }
        stable = (r == ALIGN_MOVED) ? 0 : stable + 1;
        const ULONGLONG elapsed = GetTickCount64() - start;
        // Aligned and stable: done. Never scrollable (large window): give up a bit later.
        if (stable >= 4 && elapsed > (r == ALIGN_DONE ? 2500u : 6000u)) return;
    }
}

static DWORD WINAPI ScrollThread(LPVOID) {
    if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        {
            ComPtr<IUIAutomation> uia;
            if (SUCCEEDED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia))))
                ScrollToCustomSettings(uia.Get());
        }
        CoUninitialize();
    }
    InterlockedExchange(&g_scrollJob, 0);
    return 0;
}

static void OpenGraphicsSettings() {
    AllowSetForegroundWindow(ASFW_ANY);
    ShellExecuteW(nullptr, L"open", kGraphicsUri, nullptr, nullptr, SW_SHOWNORMAL);
    if (InterlockedCompareExchange(&g_scrollJob, 1, 0) == 0) {
        HANDLE t = CreateThread(nullptr, 0, ScrollThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
        else InterlockedExchange(&g_scrollJob, 0);
    }
}

// Control Panel > Power Options (where the Balanced plan can be selected).
static void OpenPowerOptions() {
    AllowSetForegroundWindow(ASFW_ANY);
    ShellExecuteW(nullptr, L"open", L"control.exe", L"/name Microsoft.PowerOptions", nullptr, SW_SHOWNORMAL);
}

// ---------------------------------------------------------------- driver updates
//
// AMD chipset — installed version: "AMD Chipset Software" entry of the installed programs list
// (HKLM registry, readable without admin rights); latest version: official AMD page, line
// "AMD Chipset Drivers ... Revision Number x.xx.xx.xxx" (static HTML).
// Graphics driver — see the GPU section below.
// One check every 12 h, on a worker thread, without any personal data (User-Agent "CcdParkWidget/1.0").

struct ChipsetInfo {
    bool         checked = false;
    std::wstring installed;   // empty = AMD chipset software not found
    std::wstring latest;      // empty = not read (see error)
    std::wstring error;
    SYSTEMTIME   when{};
};

static ChipsetInfo   g_chip;
static volatile LONG g_updateJob = 0;

// Version of the first "Installed programs" entry whose name starts with prefix ("" if none).
static std::wstring InstalledProgramVersion(const wchar_t* prefix) {
    const size_t prefixLen = wcslen(prefix);
    const REGSAM views[] = { KEY_WOW64_64KEY, KEY_WOW64_32KEY };
    for (REGSAM view : views) {
        HKEY root;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0,
                          KEY_READ | view, &root) != ERROR_SUCCESS)
            continue;
        std::wstring found;
        wchar_t name[256];
        for (DWORD i = 0; found.empty(); ++i) {
            DWORD len = ARRAYSIZE(name);
            if (RegEnumKeyExW(root, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            HKEY sub;
            if (RegOpenKeyExW(root, name, 0, KEY_READ | view, &sub) != ERROR_SUCCESS) continue;
            wchar_t disp[256], ver[64];
            DWORD sz = sizeof(disp);
            if (RegGetValueW(sub, nullptr, L"DisplayName", RRF_RT_REG_SZ, nullptr, disp, &sz) == ERROR_SUCCESS &&
                _wcsnicmp(disp, prefix, prefixLen) == 0) {
                sz = sizeof(ver);
                if (RegGetValueW(sub, nullptr, L"DisplayVersion", RRF_RT_REG_SZ, nullptr, ver, &sz) == ERROR_SUCCESS) found = ver;
            }
            RegCloseKey(sub);
        }
        RegCloseKey(root);
        if (!found.empty()) return found;
    }
    return L"";
}

static std::wstring InstalledChipsetVersion() { return InstalledProgramVersion(L"AMD Chipset"); }

// Compares two "a.b.c.d" versions numerically: <0, 0 or >0.
static int CompareVersions(const std::wstring& a, const std::wstring& b) {
    const wchar_t *pa = a.c_str(), *pb = b.c_str();
    for (int part = 0; part < 6; ++part) {
        long va = wcstol(pa, const_cast<wchar_t**>(&pa), 10), vb = wcstol(pb, const_cast<wchar_t**>(&pb), 10);
        if (va != vb) return va < vb ? -1 : 1;
        if (*pa == L'.') ++pa;
        if (*pb == L'.') ++pb;
        if (!*pa && !*pb) break;
    }
    return 0;
}

static bool HttpGet(const std::wstring& url, std::string& body, std::wstring& error) {
    URL_COMPONENTS uc{ sizeof(uc) };
    wchar_t host[256], path[2048], extra[1024];
    uc.lpszHostName = host;   uc.dwHostNameLength = ARRAYSIZE(host);
    uc.lpszUrlPath = path;    uc.dwUrlPathLength = ARRAYSIZE(path);
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = ARRAYSIZE(extra);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) { error = L"invalid URL"; return false; }
    const std::wstring object = std::wstring(path) + extra;

    bool ok = false;
    HINTERNET s = WinHttpOpen(L"CcdParkWidget/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : nullptr;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", object.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                    : nullptr;
    if (r) {
        WinHttpSetTimeouts(r, 10000, 10000, 15000, 20000);
        DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_ALL;
        WinHttpSetOption(r, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));
        if (WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(r, nullptr)) {
            DWORD status = 0, len = sizeof(status);
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &status, &len, WINHTTP_NO_HEADER_INDEX);
            if (status == 200) {
                for (;;) {
                    DWORD avail = 0, read = 0;
                    if (!WinHttpQueryDataAvailable(r, &avail) || avail == 0) break;
                    size_t old = body.size();
                    body.resize(old + avail);
                    if (!WinHttpReadData(r, &body[old], avail, &read)) { body.resize(old); break; }
                    body.resize(old + read);
                    if (body.size() > 8 * 1024 * 1024) break;  // safety limit
                }
                ok = !body.empty();
                if (!ok) error = L"empty response";
            } else {
                error = L"HTTP " + std::to_wstring(status);
            }
        } else {
            const DWORD e = GetLastError();
            error = std::wstring(host) + L" unreachable (error " + std::to_wstring(e) + L")";
        }
    } else {
        error = L"connection setup failed";
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return ok;
}

// AMD driver pages: finds the package name (anchor), then the first "Revision Number" after it, and extracts
// the first "a.b.c[.d]" number, skipping tags, HTML entities and text ("Adrenalin 26.11.2 WHQL").
static std::wstring ParseAmdRevision(const std::string& html, const char* anchor) {
    for (size_t p = html.find(anchor); p != std::string::npos; p = html.find(anchor, p + 1)) {
        size_t rev = html.find("Revision", p);     // "Revision Number" (the space may be an &nbsp;)
        if (rev == std::string::npos || rev - p > 3000) continue;
        size_t i = rev + 8;
        const size_t limit = std::min(html.size(), i + 1000);
        while (i < limit) {
            const char ch = html[i];
            if (ch == '<' || ch == '&') {          // <...> tag or &...; entity
                size_t e = html.find(ch == '<' ? '>' : ';', i);
                if (e == std::string::npos) break;
                i = e + 1;
            } else if (ch >= '0' && ch <= '9') {
                break;
            } else {
                ++i;
            }
        }
        size_t j = i;
        int dots = 0;
        while (j < html.size() && ((html[j] >= '0' && html[j] <= '9') || html[j] == '.')) dots += html[j++] == '.';
        if (dots >= 2 && j - i <= 24) return std::wstring(html.begin() + i, html.begin() + j);
    }
    return L"";
}

static std::wstring ParseLatestChipset(const std::string& html) { return ParseAmdRevision(html, "AMD Chipset Drivers"); }

static ChipsetInfo CheckChipset() {
    ChipsetInfo info;
    info.checked = true;
    GetLocalTime(&info.when);
    info.installed = InstalledChipsetVersion();
    std::string body;
    if (HttpGet(g_cfg.chipsetPage, body, info.error)) {
        info.latest = ParseLatestChipset(body);
        if (info.latest.empty()) info.error = L"version not found on the AMD page (page layout changed?)";
    }
    return info;
}

static bool ChipsetUpdateAvailable(const ChipsetInfo& c) {
    return !c.installed.empty() && !c.latest.empty() && CompareVersions(c.latest, c.installed) > 0;
}

// ---------------------------------------------------------------- graphics driver (AMD or NVIDIA)
//
// Card: present display adapters (SetupAPI, no admin rights). If an NVIDIA card is present, it is the one
// checked (the Ryzen iGPU is a Radeon: next to a GeForce, the GeForce is the gaming card).
// Installed version: the card's driver key. NVIDIA: converted Windows version (32.0.16.2147 -> 621.47);
// AMD: RadeonSoftwareVersion value (Adrenalin version, e.g. 26.11.2).
// Latest version: NVIDIA -> official API (JSON); AMD -> official Radeon page, "AMD Software: Adrenalin Edition".

enum GpuVendor { GPU_NONE, GPU_AMD, GPU_NVIDIA };

struct GpuInstalled {
    GpuVendor    vendor = GPU_NONE;
    std::wstring name;         // e.g. "NVIDIA GeForce RTX 4090"
    std::wstring version;      // vendor numbering; empty = unknown
    std::wstring winVersion;   // Windows driver version (diagnostics)
};

struct GpuCheckInfo {
    bool         checked = false;
    GpuInstalled inst;                    // read again each time the menu opens
    GpuVendor    latestFor = GPU_NONE;    // vendor "latest" was read for
    std::wstring latest;                  // empty = not read (see error)
    std::wstring page;                    // page opened by "GPU driver update available"
    std::wstring error;
    SYSTEMTIME   when{};
};

static GpuCheckInfo g_gpu;

// GUID_DEVCLASS_DISPLAY (defined here to avoid INITGUID / devguid.h).
static const GUID kDisplayClassGuid = { 0x4d36e968, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } };

static std::wstring RegStr(HKEY k, const wchar_t* name) {
    wchar_t buf[512];
    DWORD sz = sizeof(buf);
    return RegGetValueW(k, nullptr, name, RRF_RT_REG_SZ, nullptr, buf, &sz) == ERROR_SUCCESS ? std::wstring(buf) : L"";
}

static bool ContainsNoCase(std::wstring s, const wchar_t* what) {
    std::wstring w = what;
    if (s.empty() || w.empty()) return false;
    CharUpperBuffW(&s[0], (DWORD)s.size());
    CharUpperBuffW(&w[0], (DWORD)w.size());
    return s.find(w) != std::wstring::npos;
}

// "a.b[.c...]": digits and dots, starts with a digit, at least one dot.
static bool IsVersionString(const std::wstring& v) {
    if (v.empty() || v.size() > 20 || !iswdigit(v[0])) return false;
    bool dot = false;
    for (wchar_t c : v) {
        if (c == L'.') dot = true;
        else if (!iswdigit(c)) return false;
    }
    return dot;
}

// Windows version of an NVIDIA driver -> NVIDIA version: the last 5 digits of the last two parts.
// 32.0.16.2147 -> 621.47; 32.0.15.6094 -> 560.94.
static std::wstring NvidiaVersion(const std::wstring& win) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (swscanf_s(win.c_str(), L"%u.%u.%u.%u", &a, &b, &c, &d) != 4 || d > 9999) return L"";
    const unsigned v = (c % 10) * 10000 + d;
    wchar_t buf[16];
    swprintf_s(buf, L"%u.%02u", v / 100, v % 100);
    return buf;
}

static GpuInstalled InstalledGpu() {
    GpuInstalled best;
    int bestRank = 0;
    HDEVINFO set = SetupDiGetClassDevsW(&kDisplayClassGuid, nullptr, nullptr, DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return best;
    SP_DEVINFO_DATA dev{ sizeof(dev) };
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dev); ++i) {
        wchar_t hwid[1024] = {};
        if (!SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, nullptr, (BYTE*)hwid,
                                               sizeof(hwid) - 2 * sizeof(wchar_t), nullptr))
            continue;
        GpuInstalled g;
        if (_wcsnicmp(hwid, L"PCI\\VEN_10DE", 12) == 0)      g.vendor = GPU_NVIDIA;
        else if (_wcsnicmp(hwid, L"PCI\\VEN_1002", 12) == 0) g.vendor = GPU_AMD;
        else continue;
        HKEY k = SetupDiOpenDevRegKey(set, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ);
        if (k != INVALID_HANDLE_VALUE) {
            g.name = RegStr(k, L"DriverDesc");
            g.winVersion = RegStr(k, L"DriverVersion");
            if (g.vendor == GPU_NVIDIA) {
                if (ContainsNoCase(RegStr(k, L"ProviderName"), L"NVIDIA")) g.version = NvidiaVersion(g.winVersion);
            } else {
                g.version = RegStr(k, L"RadeonSoftwareVersion");
                if (!IsVersionString(g.version)) g.version.clear();
            }
            RegCloseKey(k);
        }
        if (g.name.empty()) {
            wchar_t desc[256] = {};
            if (SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_DEVICEDESC, nullptr, (BYTE*)desc,
                                                  sizeof(desc) - sizeof(wchar_t), nullptr))
                g.name = desc;
        }
        // NVIDIA first (gaming card next to the Radeon iGPU), then a card whose version is known.
        const int rank = 1 + (g.vendor == GPU_NVIDIA ? 2 : 0) + (g.version.empty() ? 0 : 1);
        if (rank > bestRank) { best = g; bestRank = rank; }
    }
    SetupDiDestroyDeviceInfoList(set);
    if (best.vendor == GPU_AMD && best.version.empty()) {  // fallback: "AMD Software" entry of the installed programs
        std::wstring v = InstalledProgramVersion(L"AMD Software");
        unsigned major = 0;
        if (IsVersionString(v) && swscanf_s(v.c_str(), L"%u.", &major) == 1 && major >= 18 && major < 100) best.version = v;
    }
    return best;
}

// String value of a simple JSON key ("key" : "value"), with no escapes other than \/.
static std::string JsonStr(const std::string& j, const char* key) {
    const std::string k = std::string("\"") + key + "\"";
    size_t p = j.find(k);
    if (p == std::string::npos) return "";
    p += k.size();
    while (p < j.size() && (j[p] == ' ' || j[p] == '\t' || j[p] == '\r' || j[p] == '\n' || j[p] == ':')) ++p;
    if (p >= j.size() || j[p] != '"') return "";
    const size_t e = j.find('"', p + 1);
    if (e == std::string::npos || e - p > 512) return "";
    std::string v;
    for (size_t i = p + 1; i < e; ++i)
        if (!(j[i] == '\\' && i + 1 < e && j[i + 1] == '/')) v += j[i];
    return v;
}

// URL received from the network: only opened if it stays on the expected site and contains nothing unusual.
static bool IsSafeUrl(const std::string& url, const char* prefix) {
    if (url.size() > 300 || url.compare(0, strlen(prefix), prefix) != 0) return false;
    for (char c : url)
        if (c <= ' ' || c >= 0x7f || c == '"' || c == '\'' || c == '<' || c == '>' || c == '\\') return false;
    return true;
}

static GpuCheckInfo CheckGpu() {
    GpuCheckInfo g;
    g.checked = true;
    GetLocalTime(&g.when);
    g.inst = InstalledGpu();
    std::string body;
    if (g.inst.vendor == GPU_NVIDIA) {
        g.page = kNvidiaDriversPage;
        if (HttpGet(kNvidiaLookup, body, g.error)) {
            const std::string v = JsonStr(body, "Version"), url = JsonStr(body, "DetailsURL");
            const std::wstring wv(v.begin(), v.end());
            if (JsonStr(body, "Success") == "1" && IsVersionString(wv)) g.latest = wv;
            else g.error = L"version not found in NVIDIA's answer (API changed?)";
            if (IsSafeUrl(url, "https://www.nvidia.com/")) g.page.assign(url.begin(), url.end());  // this driver's page
        }
    } else if (g.inst.vendor == GPU_AMD) {
        g.page = g_cfg.radeonPage;
        if (HttpGet(g_cfg.radeonPage, body, g.error)) {
            g.latest = ParseAmdRevision(body, "Adrenalin Edition");
            if (g.latest.empty()) g.error = L"version not found on the AMD page (page layout changed?)";
        }
    } else {
        g.error = L"no AMD or NVIDIA graphics card found";  // no request sent
    }
    if (!g.latest.empty()) g.latestFor = g.inst.vendor;
    return g;
}

static bool GpuUpdateAvailable(const GpuCheckInfo& g) {
    return g.inst.vendor != GPU_NONE && g.inst.vendor == g.latestFor && !g.inst.version.empty() &&
           CompareVersions(g.latest, g.inst.version) > 0;
}

static std::wstring GpuDiagnostic(const GpuCheckInfo& g) {
    if (g.inst.vendor == GPU_NONE) return L"GPU: no AMD or NVIDIA graphics card found (no GPU driver check)";
    const bool nv = g.inst.vendor == GPU_NVIDIA;
    std::wstring t = L"GPU: " + (g.inst.name.empty() ? std::wstring(nv ? L"NVIDIA" : L"AMD") : g.inst.name);
    t += L"\r\nGPU driver installed: ";
    t += g.inst.version.empty() ? std::wstring(nv ? L"unknown (not an NVIDIA driver?)" : L"unknown (RadeonSoftwareVersion not found)")
                                : g.inst.version;
    if (!g.inst.winVersion.empty()) t += L"  [Windows driver " + g.inst.winVersion + L"]";
    t += nv ? L"\r\nLatest Game Ready driver (nvidia.com): " : L"\r\nLatest Adrenalin (amd.com): ";
    if (!g_cfg.gpuCheck) {
        t += L"check disabled (GpuCheck=0)";
    } else if (!g.checked) {
        t += L"not checked yet (first check 20 s after start)";
    } else if (!g.latest.empty() && g.latestFor != g.inst.vendor) {
        t += L"checked for another graphics card, next check within 12 h";
    } else {
        wchar_t when[32];
        swprintf_s(when, L"  (checked %02u:%02u)", g.when.wHour, g.when.wMinute);
        t += (g.latest.empty() ? L"unavailable - " + g.error : g.latest) + when;
        if (!g.inst.version.empty() && !g.latest.empty())
            t += GpuUpdateAvailable(g) ? L"\r\n=> update available" : L"\r\n=> up to date";
    }
    return t;
}

// ---------------------------------------------------------------- background check

struct UpdateResult {
    bool         chipDone = false, gpuDone = false;
    ChipsetInfo  chip;
    GpuCheckInfo gpu;
};

static DWORD WINAPI UpdateThread(LPVOID hwnd) {
    auto* r = new UpdateResult;
    if (g_cfg.chipsetCheck) { r->chip = CheckChipset(); r->chipDone = true; }
    if (g_cfg.gpuCheck)     { r->gpu = CheckGpu();      r->gpuDone = true; }
    if (!PostMessageW((HWND)hwnd, WM_APP_UPDATES, 0, (LPARAM)r)) delete r;  // the window takes ownership
    InterlockedExchange(&g_updateJob, 0);
    return 0;
}

static void StartUpdateCheck(HWND hwnd) {
    if ((!g_cfg.chipsetCheck && !g_cfg.gpuCheck) || InterlockedCompareExchange(&g_updateJob, 1, 0) != 0) return;
    HANDLE t = CreateThread(nullptr, 0, UpdateThread, hwnd, 0, nullptr);
    if (t) CloseHandle(t);
    else InterlockedExchange(&g_updateJob, 0);
}

static std::wstring ChipsetDiagnostic(const ChipsetInfo& c) {
    std::wstring t = L"AMD chipset software installed: ";
    t += c.installed.empty() ? L"not found in installed programs" : c.installed;
    t += L"\r\nLatest on amd.com: ";
    if (!g_cfg.chipsetCheck) {
        t += L"check disabled (ChipsetCheck=0)";
    } else if (!c.checked) {
        t += L"not checked yet (first check 20 s after start)";
    } else {
        wchar_t when[32];
        swprintf_s(when, L"  (checked %02u:%02u)", c.when.wHour, c.when.wMinute);
        t += (c.latest.empty() ? L"unavailable - " + c.error : c.latest) + when;
        if (!c.installed.empty() && !c.latest.empty())
            t += ChipsetUpdateAvailable(c) ? L"\r\n=> update available" : L"\r\n=> up to date";
    }
    return t;
}

// ---------------------------------------------------------------- Windows 10 / Windows 11 themes
//
// The taskbar clock's own font, size and smoothing, without outline. Medium is the clock's size; Small and Large are
// the same style, one step down and up. Windows 10: Segoe UI drawn by the theme engine (DrawThemeTextEx). Windows 11:
// Segoe UI Variable drawn by DirectWrite, with fixed-width digits. Both smooth in shades of gray and give real
// transparency, so the text sits on the taskbar the way the clock does. Their DLLs are only loaded for these themes.

static const float kClockPx[] = { 11.f, 12.f, 14.f };   // text size at 100 % scaling (the clock is 12)

// The label box in a Windows theme, ready to be copied into the layered window.
struct ClockLabel {
    int W = 0, H = 0;          // same size for every state: the widest label
    std::vector<BYTE> px;      // W x H premultiplied BGRA
};

// true when the taskbar is in light mode: the clock is then written in black.
static bool TaskbarIsLight() {
    DWORD v = 0, size = sizeof(v);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS && v != 0;
}

// Windows 10 clock: Segoe UI, drawn by the theme engine.
class ThemeText {
public:
    explicit ThemeText(float px)
        : theme_(OpenThemeData(nullptr, L"Window")),
          font_(CreateFontW(-std::lround(px), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI")) {}
    ~ThemeText() {
        if (font_) DeleteObject(font_);
        if (theme_) CloseThemeData(theme_);
    }
    ThemeText(const ThemeText&) = delete;
    ThemeText& operator=(const ThemeText&) = delete;

    bool Valid() const { return theme_ && font_; }   // no theme engine in high contrast mode

    SIZE Measure(const std::wstring& s) const {
        SIZE size{};
        HDC dc = CreateCompatibleDC(nullptr);
        HGDIOBJ old = SelectObject(dc, font_);
        GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &size);
        SelectObject(dc, old);
        DeleteDC(dc);
        return size;
    }

    // dc holds a transparent top-down 32-bit bitmap of w x h pixels.
    void Draw(HDC dc, int x, int y, int w, int h, const std::wstring& s, COLORREF color) const {
        HGDIOBJ old = SelectObject(dc, font_);
        DTTOPTS o{ sizeof(o) };
        o.dwFlags = DTT_COMPOSITED | DTT_TEXTCOLOR;
        o.crText = color;
        RECT r{ x, y, w, h };
        DrawThemeTextEx(theme_, dc, 0, 0, s.c_str(), -1, DT_SINGLELINE | DT_LEFT | DT_TOP | DT_NOPREFIX, &r, &o);
        SelectObject(dc, old);
    }

private:
    HTHEME theme_;
    HFONT  font_;
};

static ComPtr<IDWriteFactory> g_dwrite;
static ComPtr<ID2D1Factory>   g_d2d;

// Windows 11 clock: Segoe UI Variable at the optical size of its point size (12 px = 9 pt). Plain Segoe UI where
// the variable font does not exist (Windows 10), or when asked for.
static ComPtr<IDWriteTextFormat> ClockFormat(float px, bool variable) {
    ComPtr<IDWriteTextFormat> format;
    ComPtr<IDWriteFactory6> factory6;
    ComPtr<IDWriteFontCollection2> fonts;
    UINT32 index = 0;
    BOOL found = FALSE;
    if (variable && SUCCEEDED(g_dwrite.As(&factory6)) &&
        SUCCEEDED(factory6->GetSystemFontCollection(FALSE, DWRITE_FONT_FAMILY_MODEL_TYPOGRAPHIC, &fonts)) &&
        SUCCEEDED(fonts->FindFamilyName(L"Segoe UI Variable", &index, &found)) && found) {
        const DWRITE_FONT_AXIS_VALUE axes[] = { { DWRITE_FONT_AXIS_TAG_OPTICAL_SIZE, px * 0.75f },
                                                { DWRITE_FONT_AXIS_TAG_WEIGHT, 400.f } };
        ComPtr<IDWriteTextFormat3> format3;
        if (SUCCEEDED(factory6->CreateTextFormat(L"Segoe UI Variable", nullptr, axes, ARRAYSIZE(axes), px, L"en-us", &format3))) {
            format3->SetAutomaticFontAxes(DWRITE_AUTOMATIC_FONT_AXES_NONE);
            format = format3;
        }
    }
    if (!format)
        g_dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                   DWRITE_FONT_STRETCH_NORMAL, px, L"en-us", &format);
    return format;
}

static ComPtr<IDWriteTextLayout> ClockLayout(IDWriteTextFormat* format, const std::wstring& s) {
    ComPtr<IDWriteTextLayout> layout;
    if (!format || FAILED(g_dwrite->CreateTextLayout(s.c_str(), (UINT32)s.size(), format, 4096.f, 256.f, &layout)))
        return nullptr;
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    ComPtr<IDWriteTypography> typography;   // fixed-width digits, like the clock
    if (SUCCEEDED(g_dwrite->CreateTypography(&typography))) {
        typography->AddFontFeature({ DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1 });
        layout->SetTypography(typography.Get(), { 0, (UINT32)s.size() });
    }
    return layout;
}

// Draws a layout with its top left corner at pixel (x, y) of the w x h bitmap selected in dc.
static bool DrawClockLayout(HDC dc, int w, int h, UINT dpi, int x, int y, IDWriteTextLayout* layout, COLORREF color) {
    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,   // no GPU driver to load
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), (float)dpi, (float)dpi);
    ComPtr<ID2D1DCRenderTarget> target;
    ComPtr<ID2D1SolidColorBrush> brush;
    const RECT r{ 0, 0, w, h };
    if (!g_d2d && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, g_d2d.GetAddressOf()))) return false;
    if (FAILED(g_d2d->CreateDCRenderTarget(&props, &target)) || FAILED(target->BindDC(dc, &r))) return false;
    const D2D1_COLOR_F c = D2D1::ColorF(GetRValue(color) / 255.f, GetGValue(color) / 255.f, GetBValue(color) / 255.f);
    if (FAILED(target->CreateSolidColorBrush(c, &brush))) return false;
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target->BeginDraw();
    target->DrawTextLayout(D2D1::Point2F(x * 96.f / dpi, y * 96.f / dpi), layout, brush.Get());
    return SUCCEEDED(target->EndDraw());
}

// Left edge of a text w wide in a box boxW wide that keeps pad free on each side, as TextAlign says.
static float AlignedX(float boxW, float pad, float w) {
    if (g_cfg.align == AL_LEFT) return pad;
    if (g_cfg.align == AL_RIGHT) return boxW - pad - w;
    return (boxW - w) / 2.f;
}

// Builds the label of state st in the current Windows theme: aligned in a box of fixed size, with the
// clickable area already in it. false = it could not be drawn (the Default look is used instead).
static bool BuildClockLabel(State st, UINT dpi, bool light, ClockLabel& out) {
    const float scale = dpi / 96.f;
    const float px = kClockPx[g_cfg.size];
    COLORREF color = g_labelColor[st];
    if (light && color == RGB(255, 255, 255)) color = RGB(0, 0, 0);   // white is the clock's color on a dark taskbar

    std::unique_ptr<ThemeText> gdi;
    if (g_cfg.theme == TH_WIN10) {
        gdi = std::make_unique<ThemeText>(px * scale);
        if (!gdi->Valid()) gdi.reset();   // DirectWrite with Segoe UI instead
    }
    ComPtr<IDWriteTextFormat> format;
    if (!gdi) {
        if (!g_dwrite && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                                    reinterpret_cast<IUnknown**>(g_dwrite.GetAddressOf()))))
            return false;
        format = ClockFormat(px, g_cfg.theme == TH_WIN11);
    }

    ComPtr<IDWriteTextLayout> layout;   // of the state to show
    SIZE widest{}, shown{};
    for (int i = 0; i < ST_COUNT; ++i) {
        SIZE size{};
        if (gdi) {
            size = gdi->Measure(g_labelText[i]);
        } else {
            ComPtr<IDWriteTextLayout> l = ClockLayout(format.Get(), g_labelText[i]);
            DWRITE_TEXT_METRICS m{};
            if (!l || FAILED(l->GetMetrics(&m))) return false;
            size = { (LONG)std::ceil(m.widthIncludingTrailingWhitespace * scale), (LONG)std::ceil(m.height * scale) };
            if (i == st) layout = l;
        }
        widest.cx = std::max(widest.cx, size.cx);
        widest.cy = std::max(widest.cy, size.cy);
        if (i == st) shown = size;
    }

    const int pad = (int)std::lround(2 * scale);
    const int W = widest.cx + 2 * pad, H = widest.cy + 2 * pad;
    const int x = (int)AlignedX((float)W, (float)pad, (float)shown.cx), y = pad;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);   // starts fully transparent
    bool ok = dib && bits;
    if (ok) {
        HGDIOBJ old = SelectObject(dc, dib);
        if (gdi) gdi->Draw(dc, x, y, W, H, g_labelText[st], color);
        else     ok = DrawClockLayout(dc, W, H, dpi, x, y, layout.Get(), color);
        GdiFlush();
        if (ok) out.px.assign((const BYTE*)bits, (const BYTE*)bits + (size_t)W * H * 4);
        SelectObject(dc, old);
    }
    if (dib) DeleteObject(dib);
    DeleteDC(dc);
    if (!ok) return false;

    // Alpha = 0: clicks go through. Alpha = 1 around the displayed text: invisible but clickable.
    const int hitRight = std::min(W, x + (int)shown.cx + pad);
    for (int row = 0; row < H; ++row)
        for (int col = std::max(0, x - pad); col < hitRight; ++col) {
            BYTE& alpha = out.px[((size_t)row * W + col) * 4 + 3];
            if (alpha == 0) alpha = 1;
        }
    out.W = W;
    out.H = H;
    return true;
}

// ---------------------------------------------------------------- window

static HWND          g_hwnd = nullptr;
static HWINEVENTHOOK g_fgHook = nullptr;
static bool          g_demo = false;
static int           g_demoTick = 0;
static bool          g_busy = false;       // menu or dialog box open
static bool          g_dragging = false;
static bool          g_clickArmed = false;  // left button pressed on the locked text
static POINT         g_dragOff{};
static int           g_w = 0, g_h = 0;
static State         g_state = ST_NODATA;

// Builds the text outline (placed in a fixed-size box) and the size of that box.
static void BuildLabel(State st, UINT dpi, GraphicsPath& path, int& W, int& H, float& outline) {
    const float emPx = kSizesPt[g_cfg.size] * dpi / 72.f;
    outline = std::max(1.5f, emPx * 0.11f);
    const float pad = outline + 2.f * dpi / 96.f;

    FontFamily semibold(L"Segoe UI Semibold"), regular(L"Segoe UI");
    const FontFamily* fam = &semibold;
    INT style = FontStyleRegular;
    if (semibold.GetLastStatus() != Ok) {
        fam = regular.GetLastStatus() == Ok ? &regular : FontFamily::GenericSansSerif();
        style = FontStyleBold;
    }
    const StringFormat* fmt = StringFormat::GenericTypographic();

    // Fixed-size box (the widest of the labels): the text does not "jump" when the state changes.
    float maxW = 0, maxH = 0;
    for (int i = 0; i < ST_COUNT; ++i) {
        GraphicsPath p;
        p.AddString(g_labelText[i].c_str(), -1, fam, style, emPx, PointF(0, 0), fmt);
        RectF b;
        p.GetBounds(&b);
        maxW = std::max(maxW, b.Width);
        maxH = std::max(maxH, b.Height);
    }
    W = (int)std::ceil(maxW + 2 * pad);
    H = (int)std::ceil(maxH + 2 * pad);

    path.AddString(g_labelText[st].c_str(), -1, fam, style, emPx, PointF(0, 0), fmt);
    RectF cb;
    path.GetBounds(&cb);
    // Placed as TextAlign says. The box does not move, so the text keeps its left edge, its center or its right edge
    // when the state changes. Vertically centered.
    Matrix m;
    m.Translate(std::round(AlignedX((float)W, pad, cb.Width) - cb.X), std::round((H - cb.Height) / 2.f - cb.Y));
    path.Transform(&m);
}

// Semi-opaque dark outline + colored fill: readable on light and dark backgrounds alike.
static void PaintLabel(Graphics& g, GraphicsPath& path, float outline, State st) {
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    Pen pen(Color(200, 0, 0, 0), outline * 2);
    pen.SetLineJoin(LineJoinRound);
    g.DrawPath(&pen, &path);
    const COLORREF c = g_labelColor[st];
    SolidBrush brush(Color(255, GetRValue(c), GetGValue(c), GetBValue(c)));
    g.FillPath(&brush, &path);
}

// Draws the current state; the window is placed by its RIGHT edge (right) and top edge (y), so that
// changing the text, size or screen never moves the right edge of the box.
static void Render(int right, int y) {
    UINT dpi = GetDpiForWindow(g_hwnd);
    if (!dpi) dpi = 96;
    GraphicsPath path;
    int W = 0, H = 0;
    float outline = 0;
    ClockLabel clock;   // Windows 10 / 11 themes (stays empty with the Default look)
    if (g_cfg.theme != TH_DEFAULT && BuildClockLabel(g_state, dpi, TaskbarIsLight(), clock)) {
        W = clock.W;
        H = clock.H;
    } else {
        BuildLabel(g_state, dpi, path, W, H, outline);
    }
    const int x = right - W;

    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib && bits) {
        HGDIOBJ old = SelectObject(mem, dib);
        if (!clock.px.empty()) {
            memcpy(bits, clock.px.data(), clock.px.size());
        } else {
            Bitmap bmp(W, H, W * 4, PixelFormat32bppPARGB, (BYTE*)bits);
            Graphics g(&bmp);
            // Alpha = 0: clicks go through (the box is as wide as the longest text and may cover
            // taskbar icons). Alpha = 1 around the displayed text: invisible but clickable, otherwise
            // only the pixels of the letters would catch the mouse.
            g.Clear(Color(0, 0, 0, 0));
            RectF tb;
            path.GetBounds(&tb);
            const REAL hitPad = outline + 2.f * dpi / 96.f;
            tb.Inflate(hitPad, hitPad);
            const INT hx = std::max(0, (INT)std::floor(tb.X)), hy = std::max(0, (INT)std::floor(tb.Y));
            const INT hr = std::min(W, (INT)std::ceil(tb.GetRight())), hb = std::min(H, (INT)std::ceil(tb.GetBottom()));
            SolidBrush hit(Color(1, 0, 0, 0));
            g.FillRectangle(&hit, hx, hy, hr - hx, hb - hy);
            PaintLabel(g, path, outline, g_state);
        }
        POINT dst{ x, y }, src{ 0, 0 };
        SIZE sz{ W, H };
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(g_hwnd, screen, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA);
        SelectObject(mem, old);
        DeleteObject(dib);
    }
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    g_w = W;
    g_h = H;
}

// --render <file.png>: preview of every state on a dark and a light background (used for tests and docs).
static int RenderPreview(const wchar_t* file) {
    const UINT dpi = 144;
    GraphicsPath probe;
    int W = 0, H = 0;
    float outline = 0;
    BuildLabel(ST_ALL, dpi, probe, W, H, outline);
    ClockLabel clock;
    const bool themed = g_cfg.theme != TH_DEFAULT && BuildClockLabel(ST_ALL, dpi, false, clock);
    if (themed) {
        W = clock.W;
        H = clock.H;
    }
    Bitmap out(W * 2, H * ST_COUNT, PixelFormat32bppARGB);
    Graphics g(&out);
    SolidBrush dark(Color(255, 30, 30, 30)), light(Color(255, 235, 235, 235));
    g.FillRectangle(&dark, 0, 0, W, H * ST_COUNT);
    g.FillRectangle(&light, W, 0, W, H * ST_COUNT);
    for (int st = 0; st < ST_COUNT; ++st)
        for (int c = 0; c < 2; ++c) {
            if (themed) {   // left: on a dark taskbar, right: on a light one
                BuildClockLabel((State)st, dpi, c == 1, clock);
                Bitmap label(W, H, W * 4, PixelFormat32bppPARGB, clock.px.data());
                g.DrawImage(&label, c * W, st * H, W, H);
                continue;
            }
            GraphicsPath p;
            BuildLabel((State)st, dpi, p, W, H, outline);
            Matrix m;
            m.Translate((REAL)(c * W), (REAL)(st * H));
            p.Transform(&m);
            PaintLabel(g, p, outline, (State)st);
        }
    static const CLSID kPng = { 0x557cf406, 0x1a04, 0x11d3, { 0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e } };
    return out.Save(file, &kPng, nullptr) == Ok ? 0 : 2;
}

static void RenderInPlace() {
    RECT r;
    GetWindowRect(g_hwnd, &r);
    Render(r.right, r.top);
}

static void SavePosition() {
    RECT r;
    GetWindowRect(g_hwnd, &r);
    g_cfg.right = r.right;
    g_cfg.y = r.top;
    SaveSettings();
}

// If the saved position is no longer on a screen (monitor unplugged...), go back to the top center of the primary screen.
static void EnsureOnScreen(bool forceDefault) {
    RECT r;
    GetWindowRect(g_hwnd, &r);
    RECT probe{ r.left, r.top, r.left + g_w, r.top + g_h };
    if (!forceDefault && MonitorFromRect(&probe, MONITOR_DEFAULTTONULL)) return;
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &mi);
    int x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - g_w) / 2;
    int y = mi.rcWork.top + 8;
    Render(x + g_w, y);
}

// ---------------------------------------------------------------- hiding over VM windows
//
// The widget stays on top of everything, including a Hyper-V virtual machine window (vmconnect.exe) when the
// widget runs on the host. While the foreground window belongs to one of the HideOver programs and covers the
// widget, the widget hides; it comes back as soon as another window is in front or the VM window moves away.

static bool g_hiddenOver = false;

static std::wstring ProcessExeName(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"";
    wchar_t path[MAX_PATH * 2];
    DWORD n = ARRAYSIZE(path);
    std::wstring name;
    if (QueryFullProcessImageNameW(h, 0, path, &n)) {
        const wchar_t* slash = wcsrchr(path, L'\\');
        name = slash ? slash + 1 : path;
    }
    CloseHandle(h);
    return name;
}

// true if exe is in the HideOver list ("vmconnect.exe; mstsc.exe", case-insensitive).
static bool InHideOverList(const std::wstring& exe) {
    const std::wstring& list = g_cfg.hideOver;
    if (exe.empty()) return false;
    for (size_t pos = 0; pos <= list.size();) {
        size_t end = list.find_first_of(L";,", pos);
        if (end == std::wstring::npos) end = list.size();
        const std::wstring item = Trim(list.substr(pos, end - pos));
        if (!item.empty() && _wcsicmp(item.c_str(), exe.c_str()) == 0) return true;
        pos = end + 1;
    }
    return false;
}

// true if fg belongs to a HideOver program and overlaps the widget.
static bool ShouldHideOver(HWND fg) {
    if (g_cfg.hideOver.empty() || !fg || !g_hwnd || fg == g_hwnd || IsIconic(fg)) return false;
    RECT fr, wr, both;
    if (!GetWindowRect(fg, &fr) || !GetWindowRect(g_hwnd, &wr) || !IntersectRect(&both, &fr, &wr)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid && pid != GetCurrentProcessId() && InHideOverList(ProcessExeName(pid));
}

static void UpdateVisibility(HWND fg) {
    const bool hide = ShouldHideOver(fg);
    if (hide == g_hiddenOver) return;
    g_hiddenOver = hide;
    ShowWindow(g_hwnd, hide ? SW_HIDE : SW_SHOWNOACTIVATE);
}

static void BringToTop() {
    if (g_busy || g_dragging || g_hiddenOver || !g_hwnd) return;
    SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

static std::wstring FormatLpList(const Snapshot& s, const std::vector<int>& idx, int filter /*0 all, 1 API, 2 PDH*/) {
    std::vector<int> nums;
    for (int i : idx) {
        const LpInfo& lp = s.lps[i];
        if (filter == 1 && !lp.parkedApi) continue;
        if (filter == 2 && lp.parkedPdh != 1) continue;
        nums.push_back(lp.group * 64 + lp.index);
    }
    if (nums.empty()) return L"none";
    std::wstring out;
    wchar_t buf[32];
    for (size_t i = 0; i < nums.size();) {
        size_t j = i;
        while (j + 1 < nums.size() && nums[j + 1] == nums[j] + 1) ++j;
        if (j > i) swprintf_s(buf, L"%d-%d", nums[i], nums[j]);
        else       swprintf_s(buf, L"%d", nums[i]);
        if (!out.empty()) out += L", ";
        out += buf;
        i = j + 1;
    }
    return out;
}

static std::wstring DiagnosticText() {
    Snapshot s = TakeSnapshot(true);
    std::wstring t;
    wchar_t buf[512];
    if (!s.ok) {
        t = L"Could not read GetSystemCpuSetInformation.";
    } else {
        swprintf_s(buf, L"Detection source: %s\r\n\"Parked\" threshold: %d %% of a CCD's logical processors\r\n",
                   g_cfg.source == SRC_PDH ? L"performance counters" : L"CPU Sets API", g_cfg.threshold);
        t += buf;
        swprintf_s(buf, L"CCD split: %s\r\n\r\n",
                   s.splitByLlc ? L"by L3 cache (real topology)" : L"half / half (only one L3 cache visible)");
        t += buf;
        for (int c = 0; c < 2; ++c) {
            int n = (int)s.ccd[c].size();
            swprintf_s(buf, L"CCD%d: logical processors %s  (%d)\r\n", c, FormatLpList(s, s.ccd[c], 0).c_str(), n);
            t += buf;
            swprintf_s(buf, L"    parked (CPU Sets API): %d/%d  [%s]\r\n", s.parkedApi[c], n, FormatLpList(s, s.ccd[c], 1).c_str());
            t += buf;
            if (s.pdhOk)
                swprintf_s(buf, L"    parked (Parking Status counter): %d/%d  [%s]\r\n\r\n", s.parkedPdh[c], n, FormatLpList(s, s.ccd[c], 2).c_str());
            else
                swprintf_s(buf, L"    parked (Parking Status counter): counter unavailable\r\n\r\n");
            t += buf;
        }
        static const wchar_t* kKind[] = { L"unknown", L"power saver", L"balanced", L"high performance" };
        t += L"Power plan: ";
        if (!s.power.ok)
            t += L"unreadable";
        else
            t += PlanName(s.power.scheme) + L"  [type: " + kKind[s.power.kind] + L"]  " +
                 (s.power.balanced ? L"OK (Windows Balanced plan)" : L"NOT the Windows Balanced plan -> core parking unreliable");
        t += L"\r\nWindows power mode: ";
        t += PowerModeText();
        t += L"\r\n\r\nDisplayed: ";
        t += g_labelText[s.state];
        t += L"\r\nSettings file: ";
        t += g_iniPath;
    }
    // Drivers: last known result (the widget checks in the background), installed versions read again.
    ChipsetInfo chip = g_chip;
    chip.installed = InstalledChipsetVersion();
    t += L"\r\n\r\n" + ChipsetDiagnostic(chip);
    GpuCheckInfo gpu = g_gpu;
    gpu.inst = InstalledGpu();
    t += L"\r\n\r\n" + GpuDiagnostic(gpu);
    return t;
}

static void ShowDiagnostic() {
    std::wstring t = DiagnosticText();
    g_busy = true;
    MessageBoxW(g_hwnd, t.c_str(), L"CcdParkWidget — diagnostics", MB_OK | MB_ICONINFORMATION | MB_TOPMOST | MB_SETFOREGROUND);
    g_busy = false;
}

// --dump <file>: writes the diagnostics (UTF-8) to a file and exits, without showing any window.
static int DumpDiagnostic(const wchar_t* path) {
    if (g_cfg.chipsetCheck) g_chip = CheckChipset();   // no window: immediate, synchronous checks
    if (g_cfg.gpuCheck)     g_gpu = CheckGpu();
    std::wstring t = DiagnosticText();
    int n = WideCharToMultiByte(CP_UTF8, 0, t.c_str(), (int)t.size(), nullptr, 0, nullptr, nullptr);
    std::string u(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, t.c_str(), (int)t.size(), &u[0], n, nullptr, nullptr);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return 2;
    DWORD w = 0;
    BOOL ok = WriteFile(f, u.data(), (DWORD)u.size(), &w, nullptr);
    CloseHandle(f);
    return ok ? 0 : 2;
}

static bool g_updateTimerOn = false;

// First update check 20 s after start, or after the checks are turned on in settings.ini.
static void ArmUpdateTimer() {
    if (g_updateTimerOn || g_demo || (!g_cfg.chipsetCheck && !g_cfg.gpuCheck)) return;
    g_updateTimerOn = SetTimer(g_hwnd, kUpdateTimerId, kUpdateFirstMs, nullptr) != 0;
}

// settings.ini saved by hand: everything is applied live. The widget stays where it is unless Right / Y changed.
static void ReloadConfig() {
    if (IsEmptyFile(g_iniPath)) {             // emptied, or caught in the middle of a save: keep the current settings
        FileStamp(g_iniPath, g_iniStamp);
        return;
    }
    RECT r;
    GetWindowRect(g_hwnd, &r);
    LoadConfig();
    if (g_cfg.right == INT_MIN) g_cfg.right = r.right;
    if (g_cfg.y == INT_MIN)     g_cfg.y = r.top;
    Render(g_cfg.right, g_cfg.y);
    EnsureOnScreen(false);
    ArmUpdateTimer();
}

static void Tick() {
    if (!g_dragging && ConfigChanged()) ReloadConfig();   // settings.ini saved by hand: applied live
    State st;
    if (g_demo) {
        st = (State)((g_demoTick++ / 2) % 4);   // ALL, CCD1, CCD0, PERF
    } else {
        st = TakeSnapshot(g_cfg.source == SRC_PDH).state;
    }
    if (st != g_state) {
        g_state = st;
        RenderInPlace();
    }
    UpdateVisibility(GetForegroundWindow());   // also catches a VM window moved over / away from the widget
    BringToTop();
}

static void ShowMenu() {
    HMENU m = CreatePopupMenu();
    HMENU mSize = CreatePopupMenu();
    HMENU mTheme = CreatePopupMenu();
    HMENU mAlign = CreatePopupMenu();
    HMENU mSrc = CreatePopupMenu();

    // At the top, separated from the rest: only when both versions are known and a newer one is published.
    // Installed versions are read again here (registry, instant): the entry goes away once the update is installed.
    if (g_chip.checked) g_chip.installed = InstalledChipsetVersion();
    if (g_gpu.checked)  g_gpu.inst = InstalledGpu();
    bool anyUpdate = false;
    if (g_cfg.chipsetCheck && ChipsetUpdateAvailable(g_chip)) {
        AppendMenuW(m, MF_STRING, ID_CHIPSET, L"Chipset update available");
        anyUpdate = true;
    }
    if (g_cfg.gpuCheck && GpuUpdateAvailable(g_gpu)) {
        AppendMenuW(m, MF_STRING, ID_GPU, L"GPU driver update available");
        anyUpdate = true;
    }
    if (anyUpdate) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_RESMON, L"Open Resource Monitor");   // its CPU tab shows each core, parked or not
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_cfg.locked ? MF_CHECKED : 0), ID_LOCK, L"Lock position");
    for (int i = 0; i < TH_COUNT; ++i) AppendMenuW(mTheme, MF_STRING, ID_THEME0 + i, kThemeNames[i]);
    CheckMenuRadioItem(mTheme, ID_THEME0, ID_THEME0 + TH_COUNT - 1, ID_THEME0 + g_cfg.theme, MF_BYCOMMAND);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)mTheme, L"Theme");
    AppendMenuW(mSize, MF_STRING, ID_SIZE0, L"Small");
    AppendMenuW(mSize, MF_STRING, ID_SIZE1, L"Medium");
    AppendMenuW(mSize, MF_STRING, ID_SIZE2, L"Large");
    CheckMenuRadioItem(mSize, ID_SIZE0, ID_SIZE2, ID_SIZE0 + g_cfg.size, MF_BYCOMMAND);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)mSize, L"Text size");
    for (int i = 0; i < AL_COUNT; ++i) AppendMenuW(mAlign, MF_STRING, ID_ALIGN0 + i, kAlignNames[i]);
    CheckMenuRadioItem(mAlign, ID_ALIGN0, ID_ALIGN0 + AL_COUNT - 1, ID_ALIGN0 + g_cfg.align, MF_BYCOMMAND);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)mAlign, L"Text align");
    AppendMenuW(mSrc, MF_STRING, ID_SRC_API, L"Windows API (CPU Sets)");
    AppendMenuW(mSrc, MF_STRING, ID_SRC_PDH, L"Performance counters (Parking Status)");
    CheckMenuRadioItem(mSrc, ID_SRC_API, ID_SRC_PDH, ID_SRC_API + g_cfg.source, MF_BYCOMMAND);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)mSrc, L"Detection source");
    AppendMenuW(m, MF_STRING, ID_SETTINGS, L"Edit settings…");
    AppendMenuW(m, MF_STRING | (IsAutostart() ? MF_CHECKED : 0), ID_AUTOSTART, L"Start with Windows");
    AppendMenuW(m, MF_STRING, ID_DIAG, L"Diagnostics…");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_EXIT, L"Exit");

    POINT pt;
    GetCursorPos(&pt);
    g_busy = true;
    SetForegroundWindow(g_hwnd);
    UINT cmd = (UINT)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, g_hwnd, nullptr);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    g_busy = false;
    DestroyMenu(m);  // also destroys the submenus

    switch (cmd) {
    case ID_CHIPSET:
        AllowSetForegroundWindow(ASFW_ANY);
        ShellExecuteW(nullptr, L"open", g_cfg.chipsetPage.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case ID_GPU:
        AllowSetForegroundWindow(ASFW_ANY);
        ShellExecuteW(nullptr, L"open", g_gpu.page.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case ID_RESMON: {
        // Full path: never picks up a resmon.exe from the current folder. ShellExecute (not CreateProcess)
        // because Resource Monitor runs elevated: Windows handles the elevation.
        wchar_t sys[MAX_PATH];
        UINT n = GetSystemDirectoryW(sys, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) break;
        AllowSetForegroundWindow(ASFW_ANY);
        ShellExecuteW(nullptr, L"open", (std::wstring(sys) + L"\\resmon.exe").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    }
    case ID_LOCK:
        g_cfg.locked = !g_cfg.locked;
        SaveSettings();
        break;
    case ID_THEME0 + TH_DEFAULT: case ID_THEME0 + TH_WIN10: case ID_THEME0 + TH_WIN11:
        g_cfg.theme = (int)cmd - ID_THEME0;
        SaveSettings();
        RenderInPlace();
        break;
    case ID_ALIGN0 + AL_LEFT: case ID_ALIGN0 + AL_CENTER: case ID_ALIGN0 + AL_RIGHT:
        g_cfg.align = (int)cmd - ID_ALIGN0;
        SaveSettings();
        RenderInPlace();
        break;
    case ID_SIZE0: case ID_SIZE1: case ID_SIZE2:
        g_cfg.size = (int)cmd - ID_SIZE0;
        SaveSettings();
        RenderInPlace();
        break;
    case ID_SRC_API: case ID_SRC_PDH:
        g_cfg.source = (int)cmd - ID_SRC_API;
        SaveSettings();
        Tick();
        break;
    case ID_SETTINGS:
        // The file is first written out in full: every setting with its current value, even when the file was
        // deleted or comes from an older version. A hand edit not applied yet is read first, not overwritten.
        if (ConfigChanged()) ReloadConfig();
        PrepareIniFile();
        SavePosition();   // also writes every other setting
        LoadLabels();
        LoadColors();
        FileStamp(g_iniPath, g_iniStamp);
        ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + g_iniPath + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        break;
    case ID_AUTOSTART:
        SetAutostart(!IsAutostart());
        break;
    case ID_DIAG:
        ShowDiagnostic();
        break;
    case ID_EXIT:
        DestroyWindow(g_hwnd);
        break;
    }
    BringToTop();
}

static void CALLBACK OnForegroundChanged(HWINEVENTHOOK, DWORD, HWND hwnd, LONG, LONG, DWORD, DWORD) {
    // A click on the taskbar brings it to the front: take the top spot back right away,
    // or hide if the new foreground window is a VM window covering the widget.
    if (hwnd == g_hwnd) return;
    UpdateVisibility(hwnd);
    BringToTop();
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;  // never steals focus

    case WM_SETCURSOR:
        // Locked: hand (click = open settings); unlocked: move arrows.
        SetCursor(LoadCursorW(nullptr, g_cfg.locked ? IDC_HAND : IDC_SIZEALL));
        return TRUE;

    case WM_LBUTTONDOWN:
        if (g_cfg.locked) {
            g_clickArmed = true;
            SetCapture(hwnd);
        } else {
            POINT pt;
            GetCursorPos(&pt);
            RECT r;
            GetWindowRect(hwnd, &r);
            g_dragOff = { pt.x - r.left, pt.y - r.top };
            g_dragging = true;
            SetCapture(hwnd);
        }
        return 0;

    case WM_MOUSEMOVE:
        if (g_dragging) {
            POINT pt;
            GetCursorPos(&pt);
            SetWindowPos(hwnd, nullptr, pt.x - g_dragOff.x, pt.y - g_dragOff.y, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;

    case WM_LBUTTONUP:
        if (g_dragging) {
            ReleaseCapture();
        } else if (g_clickArmed) {
            // Full click = button released over the text (moving away before releasing cancels it).
            g_clickArmed = false;
            ReleaseCapture();
            POINT pt;
            RECT r;
            GetCursorPos(&pt);
            GetWindowRect(hwnd, &r);
            if (g_cfg.locked && PtInRect(&r, pt)) {
                if (g_state == ST_PERF) OpenPowerOptions();   // to switch back to Balanced
                else                    OpenGraphicsSettings();
            }
        }
        return 0;

    case WM_CAPTURECHANGED:
        g_clickArmed = false;
        if (g_dragging) {
            g_dragging = false;
            SavePosition();
            BringToTop();
        }
        return 0;

    case WM_RBUTTONUP:
        if (!g_dragging) ShowMenu();
        return 0;

    case WM_TIMER:
        if (wp == kTimerId) Tick();
        if (wp == kUpdateTimerId) {
            StartUpdateCheck(hwnd);
            SetTimer(hwnd, kUpdateTimerId, kUpdateEveryMs, nullptr);  // then every 12 h
        }
        return 0;

    case WM_APP_UPDATES: {
        std::unique_ptr<UpdateResult> r((UpdateResult*)lp);
        if (r->chipDone) g_chip = r->chip;
        if (r->gpuDone)  g_gpu = r->gpu;
        return 0;
    }

    case WM_SETTINGCHANGE:
        if (g_cfg.theme != TH_DEFAULT && lp && wcscmp((const wchar_t*)lp, L"ImmersiveColorSet") == 0)
            RenderInPlace();   // light / dark taskbar switched
        break;

    case WM_DPICHANGED:
        RenderInPlace();  // moved to another screen: redraw at the new scale, without moving
        return 0;

    case WM_DISPLAYCHANGE:
        EnsureOnScreen(false);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------- entry point

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR cmdLine, int) {
    g_demo = cmdLine && wcsstr(cmdLine, L"--demo") != nullptr;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    std::wstring dumpPath, renderPath;
    bool openGraphics = false, openPower = false;
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 1; argv && i < argc; ++i) {
            if (wcscmp(argv[i], L"--open-graphics") == 0) openGraphics = true;
            if (wcscmp(argv[i], L"--open-power") == 0)    openPower = true;
            if (i + 1 >= argc) continue;
            if (wcscmp(argv[i], L"--dump") == 0)   dumpPath = argv[i + 1];
            if (wcscmp(argv[i], L"--render") == 0) renderPath = argv[i + 1];
        }
        if (argv) LocalFree(argv);
    }
    if (openGraphics) {   // same action as a left click in locked mode, without the widget
        ShellExecuteW(nullptr, L"open", kGraphicsUri, nullptr, nullptr, SW_SHOWNORMAL);
        g_scrollJob = 1;
        ScrollThread(nullptr);
        return 0;
    }
    if (openPower) {      // left-click action when "PERFORMANCE MODE ACTIVE" is shown
        OpenPowerOptions();
        return 0;
    }
    if (!dumpPath.empty() || !renderPath.empty()) {
        InitIniPath();
        LoadConfig();
        if (!dumpPath.empty()) return DumpDiagnostic(dumpPath.c_str());
        GdiplusStartupInput gsi;
        ULONG_PTR tok = 0;
        if (GdiplusStartup(&tok, &gsi, nullptr) != Ok) return 1;
        int rc = RenderPreview(renderPath.c_str());
        GdiplusShutdown(tok);
        return rc;
    }

    // Work from the exe's own folder, never from the one it was started from (e.g. the extracted download):
    // a process keeps its current folder in use, so that folder could not be renamed or deleted.
    {
        std::wstring dir = ExePath();
        const size_t slash = dir.find_last_of(L'\\');
        if (slash != std::wstring::npos) SetCurrentDirectoryW(dir.substr(0, slash + 1).c_str());
    }

    HANDLE mutex = nullptr;
    if (!g_demo) {
        mutex = CreateMutexW(nullptr, FALSE, L"Local\\CcdParkWidget.SingleInstance");
        if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    }

    InitIniPath();
    LoadConfig();

    GdiplusStartupInput gsi;
    ULONG_PTR gdipToken = 0;
    if (GdiplusStartup(&gdipToken, &gsi, nullptr) != Ok) return 1;

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"CcdParkWidgetWnd";
    RegisterClassExW(&wc);

    const bool hasRight  = g_cfg.right != INT_MIN;
    const bool hasLegacy = g_cfg.legacyX != INT_MIN;
    const bool hasPos    = g_cfg.y != INT_MIN && (hasRight || hasLegacy);
    const int  y0        = hasPos ? g_cfg.y : 0;
    // Window created (1 px) where it must appear: GetDpiForWindow then returns the DPI of the right screen.
    const int  probeX    = !hasPos ? 0 : hasRight ? g_cfg.right - 1 : g_cfg.legacyX;
    g_hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                             wc.lpszClassName, kAppName, WS_POPUP, probeX, y0, 1, 1,
                             nullptr, nullptr, hInst, nullptr);
    if (!g_hwnd) return 1;

    if (!g_demo) {
        Snapshot s = TakeSnapshot(g_cfg.source == SRC_PDH);
        g_state = s.state;
    } else {
        g_state = ST_ALL;
    }
    if (hasPos && hasRight) {
        Render(g_cfg.right, y0);
    } else if (hasPos) {
        // Old format (left edge): keep the box at the same place, then save the right edge.
        Render(g_cfg.legacyX + 1, y0);          // computes the width
        Render(g_cfg.legacyX + g_w, y0);
        if (!g_demo) SavePosition();
    } else {
        Render(1, 0);
    }
    EnsureOnScreen(!hasPos);
    ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
    UpdateVisibility(GetForegroundWindow());
    BringToTop();

    SetTimer(g_hwnd, kTimerId, kPollMs, nullptr);
    ArmUpdateTimer();
    g_fgHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                               OnForegroundChanged, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_fgHook) UnhookWinEvent(g_fgHook);
    if (g_pdhQuery) PdhCloseQuery(g_pdhQuery);
    GdiplusShutdown(gdipToken);
    if (mutex) CloseHandle(mutex);
    return 0;
}
