// CcdParkWidget — indicateur "always on top" de l'état de parking des CCD
// (Ryzen 9 9950X3D / tout CPU à deux CCD).
//
// Affiche "ALL CORES" (blanc), "CCD1 PARKED" (vert), "CCD0 PARKED" (rouge), ou
// "PERFORMANCE MODE ACTIVE" (rouge) quand le plan d'alimentation actif n'est pas Balanced
// (le core parking ne fonctionne alors pas correctement) ; textes personnalisables dans
// %APPDATA%\CcdParkWidget\labels.ini.
// Win32 natif, CRT statique : aucune dépendance à installer, aucun droit admin requis.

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
#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "powrprof.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

using namespace Gdiplus;
using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------- constantes

static const wchar_t* kAppName  = L"CcdParkWidget";
static const wchar_t* kRunKey   = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const UINT     kTimerId  = 1;
// Vérification des mises à jour (pilote chipset AMD, pilote graphique AMD / NVIDIA).
static const UINT     kUpdateTimerId = 2;
static const UINT     kUpdateFirstMs = 20 * 1000;             // 1re vérification 20 s après le démarrage
static const UINT     kUpdateEveryMs = 12 * 3600 * 1000;      // puis toutes les 12 h
static const UINT     WM_APP_UPDATES = WM_APP + 1;            // résultat de la vérification (thread → fenêtre)
// Le paquet "AMD Chipset Drivers" est le même pour toutes les cartes AM5 : la page X870E sert de référence.
static const wchar_t* kDefaultChipsetPage = L"https://www.amd.com/en/support/downloads/drivers.html/chipsets/am5/x870e.html";
// Le pilote Adrenalin est le même pour toutes les Radeon RX récentes : la page RX 9070 XT sert de référence.
static const wchar_t* kDefaultRadeonPage =
    L"https://www.amd.com/en/support/downloads/drivers.html/graphics/radeon-rx/radeon-rx-9000-series/amd-radeon-rx-9070-xt.html";
// API officielle NVIDIA : dernier pilote GeForce Game Ready WHQL, Windows 11 64 bits, DCH. Le pilote Game Ready est
// le même pour toutes les GeForce RTX ; la RTX 3080 (psid=120, pfid=929) sert de référence.
static const wchar_t* kNvidiaLookup =
    L"https://gfwsl.geforce.com/services_toolkit/services/com/nvidia/services/AjaxDriverService.php"
    L"?func=DriverManualLookup&psid=120&pfid=929&osID=57&languageCode=1033&beta=0&isWHQL=1&dltype=-1&dch=1"
    L"&upCRD=0&qnf=0&sort1=0&numberOfResults=1";
static const wchar_t* kNvidiaDriversPage = L"https://www.nvidia.com/en-us/drivers/";
static const UINT     kPollMs   = 1000;
static const float    kSizesPt[] = { 11.f, 14.f, 20.f };

enum State { ST_ALL = 0, ST_CCD1, ST_CCD0, ST_PERF, ST_NODATA, ST_COUNT };

struct LabelDef { const wchar_t* key; const wchar_t* defText; BYTE r, g, b; };
static const LabelDef kLabels[ST_COUNT] = {
    { L"AllCores",   L"ALL CORES",   255, 255, 255 },
    { L"Ccd1Parked", L"CCD1 PARKED",  60, 220,  90 },
    { L"Ccd0Parked", L"CCD0 PARKED", 255,  60,  60 },
    { L"PerformanceMode", L"PERFORMANCE MODE ACTIVE", 255, 60, 60 },
    { L"NoData",     L"NO DATA",     160, 160, 160 },
};
static std::wstring g_labelText[ST_COUNT];   // textes effectifs (labels.ini ou défaut)

enum Source { SRC_CPUSETS = 0, SRC_PDH = 1 };

enum MenuId {
    ID_CHIPSET = 5,
    ID_GPU = 6,
    ID_LOCK = 1,
    ID_SIZE0 = 10, ID_SIZE1, ID_SIZE2,
    ID_SRC_API = 20, ID_SRC_PDH,
    ID_LABELS = 25,
    ID_AUTOSTART = 30,
    ID_DIAG = 40,
    ID_EXIT = 99,
};

// Page Paramètres > Système > Écran > Graphiques.
static const wchar_t* kGraphicsUri = L"ms-settings:display-advancedgraphics";

// ---------------------------------------------------------------- réglages

struct Settings {
    int  right = INT_MIN;     // bord droit de la boîte (le texte est aligné à droite)
    int  y = INT_MIN;         // bord haut
    int  legacyX = INT_MIN;   // ancien format (bord gauche), converti au premier lancement
    bool locked = false;
    int  size = 1;
    int  source = SRC_CPUSETS;
    int  threshold = 75;   // % des processeurs logiques d'un CCD qui doivent être parqués
    bool chipsetCheck = true;            // vérifier les mises à jour du pilote chipset AMD
    std::wstring chipsetPage;            // page AMD lue et ouverte par "Chipset update available"
    bool gpuCheck = true;                // vérifier les mises à jour du pilote graphique (AMD ou NVIDIA)
    std::wstring radeonPage;             // page AMD lue et ouverte pour une Radeon
};

static Settings     g_cfg;
static std::wstring g_iniPath;
static std::wstring g_labelsPath;

static void InitIniPath() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
    std::wstring dir = (n && n < MAX_PATH) ? std::wstring(buf) : std::wstring(L".");
    dir += L"\\CcdParkWidget";
    CreateDirectoryW(dir.c_str(), nullptr);
    g_iniPath = dir + L"\\settings.ini";
    g_labelsPath = dir + L"\\labels.ini";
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
    g_cfg.source    = IniGet(L"Source", SRC_CPUSETS) == SRC_PDH ? SRC_PDH : SRC_CPUSETS;
    g_cfg.threshold = std::clamp(IniGet(L"ParkedThresholdPercent", 75), 1, 100);
    g_cfg.chipsetCheck = IniGet(L"ChipsetCheck", 1) != 0;
    g_cfg.chipsetPage  = IniGetStr(L"ChipsetPage", kDefaultChipsetPage);
    if (_wcsnicmp(g_cfg.chipsetPage.c_str(), L"https://", 8) != 0) g_cfg.chipsetPage = kDefaultChipsetPage;  // https uniquement
    g_cfg.gpuCheck   = IniGet(L"GpuCheck", 1) != 0;
    g_cfg.radeonPage = IniGetStr(L"RadeonPage", kDefaultRadeonPage);
    if (_wcsnicmp(g_cfg.radeonPage.c_str(), L"https://", 8) != 0) g_cfg.radeonPage = kDefaultRadeonPage;
}

static void SaveSettings() {
    if (g_cfg.right != INT_MIN) {
        IniSet(L"Right", g_cfg.right);
        WritePrivateProfileStringW(L"Widget", L"X", nullptr, g_iniPath.c_str());  // supprime l'ancienne clé
    }
    if (g_cfg.y != INT_MIN) IniSet(L"Y", g_cfg.y);
    IniSet(L"Locked", g_cfg.locked ? 1 : 0);
    IniSet(L"Size", g_cfg.size);
    IniSet(L"Source", g_cfg.source);
    IniSet(L"ParkedThresholdPercent", g_cfg.threshold);
    IniSet(L"ChipsetCheck", g_cfg.chipsetCheck ? 1 : 0);
    WritePrivateProfileStringW(L"Widget", L"ChipsetPage", g_cfg.chipsetPage.c_str(), g_iniPath.c_str());
    IniSet(L"GpuCheck", g_cfg.gpuCheck ? 1 : 0);
    WritePrivateProfileStringW(L"Widget", L"RadeonPage", g_cfg.radeonPage.c_str(), g_iniPath.c_str());
}

// ---------------------------------------------------------------- textes affichés (labels.ini, édité à la main)

static FILETIME g_labelsStamp{};

static const char kLabelsTemplate[] =
    "\xEF\xBB\xBF"
    "; CcdParkWidget - text displayed for each state.\r\n"
    "; Edit and save: the widget picks up the change within a second.\r\n"
    "; An empty value means the default text. Use \"quotes\" to keep leading/trailing spaces.\r\n"
    "\r\n"
    "[Labels]\r\n"
    "AllCores=ALL CORES\r\n"
    "Ccd1Parked=CCD1 PARKED\r\n"
    "Ccd0Parked=CCD0 PARKED\r\n"
    "PerformanceMode=PERFORMANCE MODE ACTIVE\r\n"
    "NoData=NO DATA\r\n";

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

// Lit un fichier texte UTF-8 (avec ou sans BOM), UTF-16 LE (BOM) ou ANSI.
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

// Ajoute à la fin de labels.ini les clés absentes (fichier créé par une version précédente du widget),
// avec leur texte par défaut, pour qu'elles soient visibles et modifiables. Le reste du fichier est intact.
static void AppendMissingLabels(const bool present[ST_COUNT], bool utf16, bool endsWithNewline) {
    std::wstring add = endsWithNewline ? L"" : L"\r\n";
    bool any = false;
    for (int i = 0; i < ST_COUNT; ++i) {
        if (present[i]) continue;
        add += std::wstring(kLabels[i].key) + L"=" + kLabels[i].defText + L"\r\n";
        any = true;
    }
    if (!any) return;
    HANDLE f = CreateFileW(g_labelsPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w = 0;
    if (utf16) {
        WriteFile(f, add.data(), (DWORD)(add.size() * sizeof(wchar_t)), &w, nullptr);
    } else {
        int n = WideCharToMultiByte(CP_UTF8, 0, add.c_str(), (int)add.size(), nullptr, 0, nullptr, nullptr);
        std::string u(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, add.c_str(), (int)add.size(), &u[0], n, nullptr, nullptr);
        WriteFile(f, u.data(), (DWORD)u.size(), &w, nullptr);
    }
    CloseHandle(f);
    FileStamp(g_labelsPath, g_labelsStamp);  // notre propre écriture ne doit pas déclencher de rechargement
}

static void LoadLabels() {
    for (int i = 0; i < ST_COUNT; ++i) g_labelText[i] = kLabels[i].defText;

    if (!FileStamp(g_labelsPath, g_labelsStamp)) {
        // Premier lancement : on crée le fichier avec les valeurs par défaut, pour que l'utilisateur le trouve.
        HANDLE f = CreateFileW(g_labelsPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            WriteFile(f, kLabelsTemplate, sizeof(kLabelsTemplate) - 1, &w, nullptr);
            CloseHandle(f);
        }
        FileStamp(g_labelsPath, g_labelsStamp);
        return;
    }

    bool utf16 = false;
    bool present[ST_COUNT] = {};
    std::wstring text = ReadTextFile(g_labelsPath, &utf16);
    for (size_t pos = 0; pos < text.size();) {
        size_t eol = text.find_first_of(L"\r\n", pos);
        if (eol == std::wstring::npos) eol = text.size();
        std::wstring line = Trim(text.substr(pos, eol - pos));
        pos = eol + 1;
        if (line.empty() || line[0] == L';' || line[0] == L'#' || line[0] == L'[') continue;
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring key = Trim(line.substr(0, eq));
        std::wstring val = Trim(line.substr(eq + 1));
        if (val.size() >= 2 && val.front() == L'"' && val.back() == L'"') val = val.substr(1, val.size() - 2);
        if (val.size() > 64) val.resize(64);
        for (int i = 0; i < ST_COUNT; ++i) {
            if (_wcsicmp(key.c_str(), kLabels[i].key) != 0) continue;
            present[i] = true;                       // clé présente, même vide (= texte par défaut)
            if (!val.empty()) g_labelText[i] = val;
        }
    }
    // Lecture vide = fichier vide, trop gros ou en cours d'enregistrement : on n'y ajoute rien.
    if (!text.empty()) AppendMissingLabels(present, utf16, text.back() == L'\n' || text.back() == L'\r');
}

// true si labels.ini a été modifié depuis la dernière lecture (vérifié à chaque tick).
static bool LabelsChanged() {
    FILETIME ft{};
    return FileStamp(g_labelsPath, ft) && CompareFileTime(&ft, &g_labelsStamp) != 0;
}

// ---------------------------------------------------------------- démarrage auto (HKCU, sans admin)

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

// ---------------------------------------------------------------- plan d'alimentation
//
// Le core parking du 9950X3D n'est fiable qu'avec le plan "Balanced" de Windows : tout autre plan actif
// (High performance, Ultimate, Power saver, ou même une copie personnalisée de Balanced) déclenche
// "PERFORMANCE MODE ACTIVE". Balanced est reconnu par son GUID fixe (indépendant de la langue).
// La "personnalité" du plan (économie / équilibré / performance) n'est lue que pour le diagnostic.

static const GUID kNoSubgroupGuid   = { 0xfea3413e, 0x7e05, 0x4911, { 0x9a, 0x71, 0x70, 0x03, 0x31, 0xf1, 0xc2, 0x94 } };
static const GUID kPersonalityGuid  = { 0x245d8541, 0x3943, 0x4422, { 0xb0, 0x25, 0x13, 0xa7, 0x84, 0xf6, 0x79, 0xb7 } };
static const GUID kPersonaSaver     = { 0xa1841308, 0x3541, 0x4fab, { 0xbc, 0x81, 0xf7, 0x15, 0x56, 0xf2, 0x0b, 0x4a } };
static const GUID kPersonaPerf      = { 0x8c5e7fda, 0xe8bf, 0x4a96, { 0x9a, 0x85, 0xa6, 0xe2, 0x3a, 0x8c, 0x63, 0x5c } };
static const GUID kPersonaBalanced  = { 0x381b4222, 0xf694, 0x41f0, { 0x96, 0x85, 0xff, 0x5b, 0xb2, 0x60, 0xdf, 0x2e } };
static const GUID& kBalancedScheme  = kPersonaBalanced;   // le plan Balanced d'origine a le même GUID que sa personnalité
// "Mode d'alimentation" de Windows 11 (Paramètres > Système > Alimentation), affiché dans le diagnostic.
static const GUID kOverlayBestPerf  = { 0xded574b5, 0x45a0, 0x4f42, { 0x87, 0x37, 0x46, 0x34, 0x5c, 0x09, 0xc2, 0x38 } };
static const GUID kOverlayBestEff   = { 0x961cc777, 0x2547, 0x4f9d, { 0x81, 0x74, 0x7d, 0x86, 0x18, 0x1b, 0x8a, 0x7a } };

enum PlanKind { PLAN_UNKNOWN, PLAN_SAVER, PLAN_BALANCED, PLAN_PERFORMANCE };

struct PowerInfo {
    bool     ok = false;
    GUID     scheme{};
    PlanKind kind = PLAN_UNKNOWN;
    bool     balanced = false;   // le plan actif est exactement le plan Balanced de Windows
};

static PowerInfo ReadPowerPlan() {
    PowerInfo p;
    GUID* active = nullptr;
    if (PowerGetActiveScheme(nullptr, &active) != ERROR_SUCCESS || !active) return p;
    p.scheme = *active;
    LocalFree(active);

    GUID persona = p.scheme;  // à défaut, les plans d'origine ont pour personnalité leur propre GUID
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

// ---------------------------------------------------------------- détection du parking

struct LpInfo {
    WORD group;
    BYTE index;       // index du processeur logique dans son groupe
    BYTE llc;         // identifiant du cache de dernier niveau (L3 = un CCD)
    bool parkedApi;   // flag Parked de GetSystemCpuSetInformation
    int  parkedPdh;   // compteur "Parking Status" : 1, 0 ou -1 (inconnu)
};

struct Snapshot {
    bool ok = false;
    bool pdhOk = false;
    bool splitByLlc = false;
    std::vector<LpInfo> lps;       // triés par (groupe, index)
    std::vector<int>    ccd[2];    // indices dans lps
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

// Compteur "\Processor Information(*)\Parking Status" — nom anglais, indépendant de la langue de Windows.
// pdh.dll est chargée en différé : elle n'est jamais chargée si cette source n'est pas utilisée.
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
    // Un CCD = un cache L3. On regroupe les processeurs logiques par (groupe, LLC)
    // puis on ordonne les groupes par plus petit numéro de processeur : le premier est le CCD0.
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
        // Un seul L3 visible (VM, topologie masquée) : moitié basse = CCD0, moitié haute = CCD1.
        int n = (int)s.lps.size(), half = n / 2;
        for (int i = 0; i < n; ++i) s.ccd[i < half ? 0 : 1].push_back(i);
        s.splitByLlc = false;
    }
}

static void ComputeParking(Snapshot& s, bool wantPdh) {
    if (!ReadCpuSets(s.lps)) return;   // ok = false → NO DATA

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
    if (p0 && p1)  // ne devrait pas arriver : on garde le plus parqué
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
    // Tout plan autre que Balanced : le parking ne se fera pas correctement, cet état prime sur les autres.
    s.power = ReadPowerPlan();
    if (s.power.ok && !s.power.balanced) s.state = ST_PERF;
    return s;
}

// ---------------------------------------------------------------- Paramètres > Système > Écran > Graphiques
//
// Il n'existe pas de lien ms-settings vers une section précise de la page : une fois la page ouverte,
// on retrouve la section "Custom settings for applications" par UI Automation et on la fait défiler
// en haut de la vue. On cherche des AutomationId (indépendants de la langue de Windows) d'éléments
// qui vivent dans cette section, puis on remonte jusqu'à l'enfant direct du ScrollViewer de la page.

static volatile LONG g_scrollJob = 0;   // 1 pendant qu'un défilement est en cours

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

// Attend que la position de défilement se stabilise (les ScrollViewer XAML animent le défilement).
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
    ALIGN_NOT_FOUND,   // page pas (encore) affichée
    ALIGN_PENDING,     // page affichée mais pas (encore) défilable : la liste des applis se charge
    ALIGN_MOVED,       // on vient de faire défiler
    ALIGN_DONE,        // section déjà en haut de la vue
};

// Une passe : retrouve la section (la page peut être reconstruite pendant son chargement),
// la rend visible si besoin, puis l'aligne en haut de la zone défilante.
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

    // Remonter jusqu'au premier ancêtre défilable : l'élément juste en dessous est la section.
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
    if (!sp) return ALIGN_DONE;   // structure inattendue : on laisse la page telle quelle

    double view = 100, pct = -1;
    RECT vr{}, gr{};
    sp->get_CurrentVerticalViewSize(&view);
    sp->get_CurrentVerticalScrollPercent(&pct);
    scroller->get_CurrentBoundingRectangle(&vr);
    section->get_CurrentBoundingRectangle(&gr);
    if (view <= 0 || view >= 100 || pct < 0 || vr.bottom <= vr.top) return ALIGN_PENDING;  // rien à faire défiler (pour l'instant)

    if (gr.bottom <= gr.top || gr.top < vr.top || gr.top >= vr.bottom) {
        // Section hors de la vue (rectangle vide) : on la fait d'abord apparaître.
        ComPtr<IUIAutomationScrollItemPattern> si;
        if (SUCCEEDED(section->GetCurrentPatternAs(UIA_ScrollItemPatternId, IID_PPV_ARGS(&si))) && si) {
            si->ScrollIntoView();
            WaitScrollSettled(sp.Get());
            sp->get_CurrentVerticalScrollPercent(&pct);
            section->get_CurrentBoundingRectangle(&gr);
        }
        if (gr.bottom <= gr.top) return ALIGN_MOVED;  // on réessaiera à la passe suivante
    }

    const double vh = vr.bottom - vr.top;
    const double maxOff = vh * 100.0 / view - vh;          // hauteur du contenu - hauteur visible
    if (maxOff <= 0) return ALIGN_DONE;
    const double margin = 12.0 * GetDpiForSystem() / 96.0;
    const double cur = pct / 100.0 * maxOff;
    const double target = std::clamp(cur + (gr.top - vr.top) - margin, 0.0, maxOff);
    if (std::fabs(target - cur) < 4.0) return ALIGN_DONE;  // déjà en place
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

    // Démarrage à froid : la page apparaît, puis la liste des applications se remplit (la page devient
    // défilable plus tard, et peut revenir en haut). On réaligne jusqu'à ce que tout soit stable.
    const ULONGLONG start = GetTickCount64();
    bool found = false;
    int stable = 0;
    while (GetTickCount64() - start < 12000) {
        Sleep(found ? 400 : 250);
        AlignResult r = AlignCustomSection(uia, anyId.Get());
        if (r == ALIGN_NOT_FOUND) {
            if (found) return;  // l'utilisateur a quitté la page ou fermé Paramètres
            continue;
        }
        if (!found) {
            found = true;
            stable = 0;
            continue;  // laisser la mise en page démarrer avant de compter
        }
        stable = (r == ALIGN_MOVED) ? 0 : stable + 1;
        const ULONGLONG elapsed = GetTickCount64() - start;
        // Aligné et stable : terminé. Jamais défilable (grande fenêtre) : on abandonne un peu plus tard.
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

// Panneau de configuration > Options d'alimentation (choix du plan : Utilisation normale / Balanced).
static void OpenPowerOptions() {
    AllowSetForegroundWindow(ASFW_ANY);
    ShellExecuteW(nullptr, L"open", L"control.exe", L"/name Microsoft.PowerOptions", nullptr, SW_SHOWNORMAL);
}

// ---------------------------------------------------------------- mises à jour des pilotes
//
// Chipset AMD — version installée : entrée "AMD Chipset Software" de la liste des programmes installés
// (registre HKLM, lisible sans droits admin) ; dernière version : page officielle AMD, ligne
// "AMD Chipset Drivers ... Revision Number x.xx.xx.xxx" (HTML statique).
// Pilote graphique — voir la section GPU plus bas.
// Une vérification toutes les 12 h, dans un thread, sans aucune donnée personnelle (User-Agent "CcdParkWidget/1.0").

struct ChipsetInfo {
    bool         checked = false;
    std::wstring installed;   // vide = logiciel chipset AMD introuvable
    std::wstring latest;      // vide = non lue (voir error)
    std::wstring error;
    SYSTEMTIME   when{};
};

static ChipsetInfo   g_chip;
static volatile LONG g_updateJob = 0;

// Version de la première entrée de "Programmes installés" dont le nom commence par prefix ("" si absente).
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

// Compare deux versions "a.b.c.d" numériquement : <0, 0 ou >0.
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
                    if (body.size() > 8 * 1024 * 1024) break;  // garde-fou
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

// Pages de pilotes AMD : cherche le nom du paquet (anchor) puis le premier "Revision Number" qui suit, et en
// extrait le premier nombre "a.b.c[.d]" en sautant balises, entités HTML et texte ("Adrenalin 26.11.2 WHQL").
static std::wstring ParseAmdRevision(const std::string& html, const char* anchor) {
    for (size_t p = html.find(anchor); p != std::string::npos; p = html.find(anchor, p + 1)) {
        size_t rev = html.find("Revision", p);     // "Revision Number" (l'espace peut être un &nbsp;)
        if (rev == std::string::npos || rev - p > 3000) continue;
        size_t i = rev + 8;
        const size_t limit = std::min(html.size(), i + 1000);
        while (i < limit) {
            const char ch = html[i];
            if (ch == '<' || ch == '&') {          // balise <...> ou entité &...;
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

// ---------------------------------------------------------------- pilote graphique (AMD ou NVIDIA)
//
// Carte : adaptateurs d'affichage présents (SetupAPI, sans droits admin). Si une NVIDIA est présente elle est
// retenue (l'iGPU du Ryzen est une Radeon : avec une GeForce, c'est elle la carte de jeu).
// Version installée : clé du pilote de la carte. NVIDIA : version Windows convertie (32.0.16.2147 -> 621.47) ;
// AMD : valeur RadeonSoftwareVersion (version Adrenalin, ex. 26.11.2).
// Dernière version : NVIDIA -> API officielle (JSON) ; AMD -> page Radeon officielle, "AMD Software: Adrenalin Edition".

enum GpuVendor { GPU_NONE, GPU_AMD, GPU_NVIDIA };

struct GpuInstalled {
    GpuVendor    vendor = GPU_NONE;
    std::wstring name;         // ex. "NVIDIA GeForce RTX 4090"
    std::wstring version;      // numérotation du constructeur ; vide = inconnue
    std::wstring winVersion;   // version Windows du pilote (diagnostic)
};

struct GpuCheckInfo {
    bool         checked = false;
    GpuInstalled inst;                    // relue à chaque ouverture du menu
    GpuVendor    latestFor = GPU_NONE;    // constructeur pour lequel "latest" a été lue
    std::wstring latest;                  // vide = non lue (voir error)
    std::wstring page;                    // page ouverte par "GPU driver update available"
    std::wstring error;
    SYSTEMTIME   when{};
};

static GpuCheckInfo g_gpu;

// GUID_DEVCLASS_DISPLAY (défini ici pour éviter INITGUID / devguid.h).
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

// "a.b[.c...]" : chiffres et points, commence par un chiffre, au moins un point.
static bool IsVersionString(const std::wstring& v) {
    if (v.empty() || v.size() > 20 || !iswdigit(v[0])) return false;
    bool dot = false;
    for (wchar_t c : v) {
        if (c == L'.') dot = true;
        else if (!iswdigit(c)) return false;
    }
    return dot;
}

// Version Windows d'un pilote NVIDIA -> version NVIDIA : les 5 derniers chiffres des deux dernières parties.
// 32.0.16.2147 -> 621.47 ; 32.0.15.6094 -> 560.94.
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
        // NVIDIA d'abord (carte de jeu à côté de l'iGPU Radeon), puis une carte dont la version est connue.
        const int rank = 1 + (g.vendor == GPU_NVIDIA ? 2 : 0) + (g.version.empty() ? 0 : 1);
        if (rank > bestRank) { best = g; bestRank = rank; }
    }
    SetupDiDestroyDeviceInfoList(set);
    if (best.vendor == GPU_AMD && best.version.empty()) {  // secours : entrée "AMD Software" des programmes installés
        std::wstring v = InstalledProgramVersion(L"AMD Software");
        unsigned major = 0;
        if (IsVersionString(v) && swscanf_s(v.c_str(), L"%u.", &major) == 1 && major >= 18 && major < 100) best.version = v;
    }
    return best;
}

// Valeur texte d'une clé JSON simple ("key" : "value"), sans échappements autres que \/.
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

// URL reçue du réseau : ouverte seulement si elle reste sur le site attendu et ne contient rien d'exotique.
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
            if (IsSafeUrl(url, "https://www.nvidia.com/")) g.page.assign(url.begin(), url.end());  // page de ce pilote
        }
    } else if (g.inst.vendor == GPU_AMD) {
        g.page = g_cfg.radeonPage;
        if (HttpGet(g_cfg.radeonPage, body, g.error)) {
            g.latest = ParseAmdRevision(body, "Adrenalin Edition");
            if (g.latest.empty()) g.error = L"version not found on the AMD page (page layout changed?)";
        }
    } else {
        g.error = L"no AMD or NVIDIA graphics card found";  // aucune requête envoyée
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

// ---------------------------------------------------------------- vérification en arrière-plan

struct UpdateResult {
    bool         chipDone = false, gpuDone = false;
    ChipsetInfo  chip;
    GpuCheckInfo gpu;
};

static DWORD WINAPI UpdateThread(LPVOID hwnd) {
    auto* r = new UpdateResult;
    if (g_cfg.chipsetCheck) { r->chip = CheckChipset(); r->chipDone = true; }
    if (g_cfg.gpuCheck)     { r->gpu = CheckGpu();      r->gpuDone = true; }
    if (!PostMessageW((HWND)hwnd, WM_APP_UPDATES, 0, (LPARAM)r)) delete r;  // la fenêtre reçoit et libère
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

// ---------------------------------------------------------------- fenêtre

static HWND          g_hwnd = nullptr;
static HWINEVENTHOOK g_fgHook = nullptr;
static bool          g_demo = false;
static int           g_demoTick = 0;
static bool          g_busy = false;       // menu ou boîte de dialogue ouverts
static bool          g_dragging = false;
static bool          g_clickArmed = false;  // bouton gauche enfoncé sur le texte verrouillé
static POINT         g_dragOff{};
static int           g_w = 0, g_h = 0;
static State         g_state = ST_NODATA;

// Construit le tracé du texte (centré dans une boîte de taille fixe) et la taille de cette boîte.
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

    // Boîte de taille fixe (la plus large des étiquettes) : le texte ne "saute" pas en changeant d'état.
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
    // Aligné à droite : le bord droit du texte est toujours au même endroit, les textes plus courts
    // "poussent" vers la gauche. Centré verticalement.
    Matrix m;
    m.Translate(std::round(W - pad - cb.Width - cb.X), std::round((H - cb.Height) / 2.f - cb.Y));
    path.Transform(&m);
}

// Contour sombre semi-opaque + remplissage couleur : lisible sur fond clair comme sur fond sombre.
static void PaintLabel(Graphics& g, GraphicsPath& path, float outline, State st) {
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    Pen pen(Color(200, 0, 0, 0), outline * 2);
    pen.SetLineJoin(LineJoinRound);
    g.DrawPath(&pen, &path);
    const LabelDef& L = kLabels[st];
    SolidBrush brush(Color(255, L.r, L.g, L.b));
    g.FillPath(&brush, &path);
}

// Dessine l'état courant ; la fenêtre est placée par son bord DROIT (right) et son bord haut (y),
// pour que changer de texte, de taille ou d'écran ne déplace jamais le bord droit du texte.
static void Render(int right, int y) {
    UINT dpi = GetDpiForWindow(g_hwnd);
    if (!dpi) dpi = 96;
    GraphicsPath path;
    int W = 0, H = 0;
    float outline = 0;
    BuildLabel(g_state, dpi, path, W, H, outline);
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
        {
            Bitmap bmp(W, H, W * 4, PixelFormat32bppPARGB, (BYTE*)bits);
            Graphics g(&bmp);
            // Alpha = 0 : les clics traversent (la boîte est aussi large que le plus long texte et peut
            // recouvrir des icônes de la barre des tâches). Alpha = 1 autour du texte affiché : invisible
            // mais cliquable, sinon seuls les pixels des lettres capteraient la souris.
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

// --render <fichier.png> : aperçu de tous les états sur fond sombre et fond clair (sert aux tests).
static int RenderPreview(const wchar_t* file) {
    const UINT dpi = 144;
    GraphicsPath probe;
    int W = 0, H = 0;
    float outline = 0;
    BuildLabel(ST_ALL, dpi, probe, W, H, outline);
    Bitmap out(W * 2, H * ST_COUNT, PixelFormat32bppARGB);
    Graphics g(&out);
    SolidBrush dark(Color(255, 30, 30, 30)), light(Color(255, 235, 235, 235));
    g.FillRectangle(&dark, 0, 0, W, H * ST_COUNT);
    g.FillRectangle(&light, W, 0, W, H * ST_COUNT);
    for (int st = 0; st < ST_COUNT; ++st)
        for (int c = 0; c < 2; ++c) {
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

// Si la position sauvegardée n'est plus sur un écran (écran débranché…), on revient en haut au centre de l'écran principal.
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

static void BringToTop() {
    if (g_busy || g_dragging || !g_hwnd) return;
    SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

static std::wstring FormatLpList(const Snapshot& s, const std::vector<int>& idx, int filter /*0 tous, 1 API, 2 PDH*/) {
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
        t += L"\r\nLabels file: ";
        t += g_labelsPath;
    }
    // Pilote chipset : dernier résultat connu (le widget vérifie en arrière-plan), version installée relue.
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

// --dump <fichier> : écrit le diagnostic (UTF-8) dans un fichier et quitte, sans afficher de fenêtre.
static int DumpDiagnostic(const wchar_t* path) {
    if (g_cfg.chipsetCheck) g_chip = CheckChipset();   // sans fenêtre : vérifications immédiates et synchrones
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

static void Tick() {
    State st;
    if (g_demo) {
        st = (State)((g_demoTick++ / 2) % 4);   // ALL, CCD1, CCD0, PERF
    } else {
        st = TakeSnapshot(g_cfg.source == SRC_PDH).state;
    }
    bool redraw = st != g_state;
    if (LabelsChanged()) {   // labels.ini modifié : rechargement à chaud
        LoadLabels();
        redraw = true;
    }
    if (redraw) {
        g_state = st;
        RenderInPlace();
    }
    BringToTop();
}

static void ShowMenu() {
    HMENU m = CreatePopupMenu();
    HMENU mSize = CreatePopupMenu();
    HMENU mSrc = CreatePopupMenu();

    // En tête, séparées du reste : seulement si les deux versions sont connues et qu'une plus récente est publiée.
    // Les versions installées sont relues ici (registre, instantané) : l'entrée disparaît dès la mise à jour faite.
    if (g_chip.checked) g_chip.installed = InstalledChipsetVersion();
    if (g_gpu.checked)  g_gpu.inst = InstalledGpu();
    bool anyUpdate = false;
    if (ChipsetUpdateAvailable(g_chip)) {
        AppendMenuW(m, MF_STRING, ID_CHIPSET, L"Chipset update available");
        anyUpdate = true;
    }
    if (GpuUpdateAvailable(g_gpu)) {
        AppendMenuW(m, MF_STRING, ID_GPU, L"GPU driver update available");
        anyUpdate = true;
    }
    if (anyUpdate) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_cfg.locked ? MF_CHECKED : 0), ID_LOCK, L"Lock position");
    AppendMenuW(mSize, MF_STRING, ID_SIZE0, L"Small");
    AppendMenuW(mSize, MF_STRING, ID_SIZE1, L"Medium");
    AppendMenuW(mSize, MF_STRING, ID_SIZE2, L"Large");
    CheckMenuRadioItem(mSize, ID_SIZE0, ID_SIZE2, ID_SIZE0 + g_cfg.size, MF_BYCOMMAND);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)mSize, L"Text size");
    AppendMenuW(mSrc, MF_STRING, ID_SRC_API, L"Windows API (CPU Sets)");
    AppendMenuW(mSrc, MF_STRING, ID_SRC_PDH, L"Performance counters (Parking Status)");
    CheckMenuRadioItem(mSrc, ID_SRC_API, ID_SRC_PDH, ID_SRC_API + g_cfg.source, MF_BYCOMMAND);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)mSrc, L"Detection source");
    AppendMenuW(m, MF_STRING, ID_LABELS, L"Edit labels…");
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
    DestroyMenu(m);  // détruit aussi les sous-menus

    switch (cmd) {
    case ID_CHIPSET:
        AllowSetForegroundWindow(ASFW_ANY);
        ShellExecuteW(nullptr, L"open", g_cfg.chipsetPage.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case ID_GPU:
        AllowSetForegroundWindow(ASFW_ANY);
        ShellExecuteW(nullptr, L"open", g_gpu.page.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case ID_LOCK:
        g_cfg.locked = !g_cfg.locked;
        SaveSettings();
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
    case ID_LABELS:
        if (GetFileAttributesW(g_labelsPath.c_str()) == INVALID_FILE_ATTRIBUTES) LoadLabels();  // recrée le fichier s'il a été supprimé
        ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + g_labelsPath + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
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
    // Un clic sur la barre des tâches la repasse devant : on reprend la main immédiatement.
    if (hwnd != g_hwnd) BringToTop();
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;  // ne vole jamais le focus

    case WM_SETCURSOR:
        // Verrouillé : main (clic = Paramètres > Graphiques) ; déverrouillé : flèches de déplacement.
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
            // Clic complet = bouton relâché au-dessus du texte (on peut annuler en sortant avant de relâcher).
            g_clickArmed = false;
            ReleaseCapture();
            POINT pt;
            RECT r;
            GetCursorPos(&pt);
            GetWindowRect(hwnd, &r);
            if (g_cfg.locked && PtInRect(&r, pt)) {
                if (g_state == ST_PERF) OpenPowerOptions();   // pour repasser en Balanced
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
            SetTimer(hwnd, kUpdateTimerId, kUpdateEveryMs, nullptr);  // ensuite toutes les 12 h
        }
        return 0;

    case WM_APP_UPDATES: {
        std::unique_ptr<UpdateResult> r((UpdateResult*)lp);
        if (r->chipDone) g_chip = r->chip;
        if (r->gpuDone)  g_gpu = r->gpu;
        return 0;
    }

    case WM_DPICHANGED:
        RenderInPlace();  // changement d'écran : on redessine à la nouvelle échelle, sans bouger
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

// ---------------------------------------------------------------- point d'entrée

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
    if (openGraphics) {   // même action que le clic gauche en mode verrouillé, sans widget
        ShellExecuteW(nullptr, L"open", kGraphicsUri, nullptr, nullptr, SW_SHOWNORMAL);
        g_scrollJob = 1;
        ScrollThread(nullptr);
        return 0;
    }
    if (openPower) {      // action du clic gauche quand "PERFORMANCE MODE ACTIVE" est affiché
        OpenPowerOptions();
        return 0;
    }
    if (!dumpPath.empty() || !renderPath.empty()) {
        InitIniPath();
        LoadSettings();
        LoadLabels();
        if (!dumpPath.empty()) return DumpDiagnostic(dumpPath.c_str());
        GdiplusStartupInput gsi;
        ULONG_PTR tok = 0;
        if (GdiplusStartup(&tok, &gsi, nullptr) != Ok) return 1;
        int rc = RenderPreview(renderPath.c_str());
        GdiplusShutdown(tok);
        return rc;
    }

    HANDLE mutex = nullptr;
    if (!g_demo) {
        mutex = CreateMutexW(nullptr, FALSE, L"Local\\CcdParkWidget.SingleInstance");
        if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    }

    InitIniPath();
    LoadSettings();
    LoadLabels();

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
    // Fenêtre créée (1 px) là où elle doit apparaître : GetDpiForWindow donne alors le DPI du bon écran.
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
        // Ancien format (bord gauche) : on garde la boîte au même endroit, puis on enregistre le bord droit.
        Render(g_cfg.legacyX + 1, y0);          // calcule la largeur
        Render(g_cfg.legacyX + g_w, y0);
        if (!g_demo) SavePosition();
    } else {
        Render(1, 0);
    }
    EnsureOnScreen(!hasPos);
    ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
    BringToTop();

    SetTimer(g_hwnd, kTimerId, kPollMs, nullptr);
    if ((g_cfg.chipsetCheck || g_cfg.gpuCheck) && !g_demo) SetTimer(g_hwnd, kUpdateTimerId, kUpdateFirstMs, nullptr);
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
