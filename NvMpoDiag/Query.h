// Queries the driver and Windows about all displays, for NvMpoDiag and NvMpoMon.
//
// Uses an undocumented driver-private escape (0x06000013) that was reverse engineered
//   from nvlddmkm.sys 621.35. Other drivers are only contacted if their file shows that they
//   have the same command, and their answers are checked against what Windows reports.
//
// The kernel requires the calling process to be an elevated administrator.

#pragma once

#include "../Common/Adapter.h"
#include "DriverFile.h"
#include "Json.h"
#include "Monitor.h"
#include "Report.h"
#include "Version.h"
#include "WindowsMpo.h"

#include <algorithm>
#include <conio.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#pragma comment (lib, "advapi32.lib")
#pragma comment (lib, "user32.lib")

// ---------------------------------------------------------------------------
// Minimal D3DKMT declarations (exported by gdi32.dll)
// ---------------------------------------------------------------------------
typedef UINT KMT_HANDLE;

struct KMT_OPENADAPTERFROMGDIDISPLAYNAME {
  WCHAR      DeviceName [32];
  KMT_HANDLE hAdapter;
  LUID       AdapterLuid;
  UINT       VidPnSourceId;
};

struct KMT_CLOSEADAPTER { KMT_HANDLE hAdapter; };

struct KMT_ESCAPE {
  KMT_HANDLE hAdapter;
  KMT_HANDLE hDevice;
  UINT       Type;                  // 0 = D3DKMT_ESCAPE_DRIVERPRIVATE
  UINT       Flags;
  VOID*      pPrivateDriverData;
  UINT       PrivateDriverDataSize;
  KMT_HANDLE hContext;
};

typedef LONG (APIENTRY *KMTOpenAdapter_pfn)(KMT_OPENADAPTERFROMGDIDISPLAYNAME*);
typedef LONG (APIENTRY *KMTCloseAdapter_pfn)(const KMT_CLOSEADAPTER*);
typedef LONG (APIENTRY *KMTEscape_pfn)(const KMT_ESCAPE*);

// ---------------------------------------------------------------------------
// NVAPI (only used to resolve the driver version)
// ---------------------------------------------------------------------------
typedef void* (__cdecl *NvQueryInterface_pfn)(uint32_t);
inline NvQueryInterface_pfn g_NvQuery = nullptr;

template <typename T> inline T NvFn (uint32_t id)
{
  return g_NvQuery ? reinterpret_cast <T> (g_NvQuery (id)) : nullptr;
}

inline bool NvInit (void)
{
  HMODULE hMod = LoadLibraryExW (L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (! hMod) return false;
  g_NvQuery  = reinterpret_cast <NvQueryInterface_pfn> (GetProcAddress (hMod, "nvapi_QueryInterface"));
  auto pInit = NvFn <int (__cdecl *)(void)> (0x0150E828);
  return pInit && pInit () == 0;
}

inline uint32_t NvDriverVersion (void)
{
  auto pGet = NvFn <int (__cdecl *)(uint32_t*, char*)> (0x2926AAAD);
  uint32_t ver = 0;
  char     branch [64] = { };
  return (pGet && pGet (&ver, branch) == 0) ? ver : 0;
}

struct TargetInfo { uint32_t id = 0; std::wstring name, devicePath; };

// VidPn target id and friendly name of the display driven by a GDI device name
inline bool GetTarget (const std::wstring& gdi, TargetInfo& out)
{
  UINT32 nPaths = 0, nModes = 0;
  if (GetDisplayConfigBufferSizes (QDC_ONLY_ACTIVE_PATHS, &nPaths, &nModes) != ERROR_SUCCESS) return false;

  std::vector <DISPLAYCONFIG_PATH_INFO> paths (nPaths);
  std::vector <DISPLAYCONFIG_MODE_INFO> modes (nModes);
  if (QueryDisplayConfig (QDC_ONLY_ACTIVE_PATHS, &nPaths, paths.data (), &nModes, modes.data (), nullptr) != ERROR_SUCCESS) return false;

  for (UINT32 i = 0; i < nPaths; i++)
  {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source = { };
    source.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size      = sizeof (source);
    source.header.adapterId = paths [i].sourceInfo.adapterId;
    source.header.id        = paths [i].sourceInfo.id;

    if (DisplayConfigGetDeviceInfo (&source.header) != ERROR_SUCCESS || gdi != source.viewGdiDeviceName) continue;

    out.id = paths [i].targetInfo.id;

    DISPLAYCONFIG_TARGET_DEVICE_NAME target = { };
    target.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    target.header.size      = sizeof (target);
    target.header.adapterId = paths [i].targetInfo.adapterId;
    target.header.id        = paths [i].targetInfo.id;

    if (DisplayConfigGetDeviceInfo (&target.header) == ERROR_SUCCESS)
    {
      out.name       = target.monitorFriendlyDeviceName;
      out.devicePath = target.monitorDevicePath;
    }
    return true;
  }
  return false;
}
// ---------------------------------------------------------------------------
inline bool IsElevated (void)
{
  HANDLE          hToken = nullptr;
  TOKEN_ELEVATION e      = { };
  DWORD           cb     = sizeof (e);
  if (! OpenProcessToken (GetCurrentProcess (), TOKEN_QUERY, &hToken)) return false;
  const bool ok = GetTokenInformation (hToken, TokenElevation, &e, sizeof (e), &cb) && e.TokenIsElevated;
  CloseHandle (hToken);
  return ok;
}

// Build and update, e.g. 26200.1234. Empty if unknown.
inline std::string WindowsBuild (void)
{
  typedef LONG (WINAPI *RtlGetVersion_pfn)(OSVERSIONINFOW*);

  std::string    out;
  OSVERSIONINFOW ver  = { sizeof (ver) };
  HMODULE        hNt  = GetModuleHandleW (L"ntdll.dll");
  auto           pGet = hNt ? reinterpret_cast <RtlGetVersion_pfn> (GetProcAddress (hNt, "RtlGetVersion")) : nullptr;
  if (! pGet || pGet (&ver) != 0) return out;
  Append (out, "%lu", ver.dwBuildNumber);

  DWORD ubr = 0, cb = sizeof (ubr);
  if (RegGetValueW (HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR", RRF_RT_REG_DWORD, nullptr, &ubr, &cb) == ERROR_SUCCESS)
    Append (out, ".%lu", ubr);
  return out;
}

struct Display { std::wstring gdi, monitor, gpu; bool nvidia; };

// Of NVIDIA, or of all graphics cards
inline std::vector <Display> ActiveDisplays (bool all)
{
  std::vector <Display> out;

  for (DWORD i = 0; ; i++) {
    DISPLAY_DEVICEW dd = { };
    dd.cb = sizeof (dd);
    if (! EnumDisplayDevicesW (nullptr, i, &dd, 0)) break;
    if (! (dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;

    const bool nvidia = (wcsstr (dd.DeviceID, L"VEN_10DE") != nullptr);
    if (! nvidia && ! all) continue;

    DISPLAY_DEVICEW mon = { };
    mon.cb = sizeof (mon);
    EnumDisplayDevicesW (dd.DeviceName, 0, &mon, 0);

    std::wstring id = mon.DeviceID;                  // MONITOR\GSM84CD\{...}\0007
    const size_t a  = id.find (L'\\');
    if (a != std::wstring::npos) {
      const size_t b = id.find (L'\\', a + 1);
      id = id.substr (a + 1, b == std::wstring::npos ? b : b - a - 1);
    }
    out.push_back ({ dd.DeviceName, id, dd.DeviceString, nvidia });
  }
  return out;
}

// Keeps the window open if this process is the only one using the console, i.e. when
//   launched from Explorer or through the UAC prompt.
struct PauseOnExit
{
  bool enabled  = true;
  UINT codePage = GetConsoleOutputCP ();

  ~PauseOnExit (void)
  {
    DWORD pids [2] = { }, mode = 0;
    if (enabled && GetConsoleProcessList (pids, 2) == 1 && GetConsoleMode (GetStdHandle (STD_OUTPUT_HANDLE), &mode))
    {
      printf ("\nPress any key to exit . . .\n");
      (void)_getwch ();
    }
    if (codePage) SetConsoleOutputCP (codePage); // This outlives the process
  }
};
inline std::string Utf8 (const std::wstring& w)
{
  if (w.empty ()) return "";
  const int n = WideCharToMultiByte (CP_UTF8, 0, w.c_str (), static_cast <int> (w.size ()), nullptr, 0, nullptr, nullptr);
  std::string s (n > 0 ? static_cast <size_t> (n) : 0, '\0');
  if (n > 0) WideCharToMultiByte (CP_UTF8, 0, w.c_str (), static_cast <int> (w.size ()), &s [0], n, nullptr, nullptr);
  return s;
}

struct QueryOptions
{
  bool           dry = false, verbose = false, json = false;
  bool           quiet   = false;         // Not an option of the user
  bool           all     = false;         // Include other graphics cards, for which there is only what Windows reports. Nor is this.
  std::string   *capture = nullptr;       // Text is added to this as well
  const wchar_t *dump    = nullptr;
};

// Returns true if there is a report
inline bool Interpret (const Buffer& buf, const Expected* win, Result& out)
{
  out.report = Parse (buf);

  if (const char* why = Distrust (buf, out.report, win)) {
    out.error = std::string ("The answer was not recognized: ") + why + ".";
    return false;
  }
  out.hasReport = true;
  return true;
}

// Text is printed as it becomes available, unless the output is JSON
inline void Say (const QueryOptions& o, const std::string& text)
{
  if (o.capture && ! o.quiet) *o.capture += text;
  if (! o.json && ! o.quiet) fwrite (text.data (), 1, text.size (), stdout);
}

// The MPO values in the driver key of an adapter
inline void ReadRegistry (adapter::Handle hAdapter, uint64_t adapterId, Gpu& out)
{
  out.hasRegistry = true;

  const std::wstring path = adapter::DriverKey (hAdapter);
  HKEY               hKey = nullptr;
  if (path.empty () || RegOpenKeyExW (HKEY_LOCAL_MACHINE, path.c_str (), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &hKey) != ERROR_SUCCESS) return;
  out.registryRead = (mpo::Read (hKey, out.registry) == ERROR_SUCCESS);
  RegCloseKey (hKey);

  if (out.registryRead)
    out.restartPending = mpo::ReadBaseline (HKEY_LOCAL_MACHINE, mpo::BaselinePath (path), adapterId, out.inEffect) && out.inEffect != out.registry;
}

// Returns true if the driver can be asked. Otherwise the reason is the error of the run.
inline bool CanAsk (const QueryOptions& o, Run& run, uint32_t ver)
{
  if (ver == 0) { run.error = "NVAPI is unavailable."; return false; }

  // Nothing is sent to a driver whose file does not show that it has the command
  std::string why;
  if (! driver::Check ({ NV_ESC_MPO_DIAG, NV_MPO_DIAG_SIZE, NV_MPO_DIAG_VER }, why)) {
    run.verified = false;
    run.error    = "This driver is not supported: " + why + ".";
    return false;
  }

  std::string note = "This driver is verified.\n";
  if (! run.verified) {
    note.clear ();
    Append (note, "This driver is compatible, but not verified (only %u.%02u is). The results may be wrong.\n",
            NV_VERIFIED_DRIVER / 100, NV_VERIFIED_DRIVER % 100);
  }
  Say (o, note);

  if (! o.dry && ! IsElevated ()) { run.error = "The driver only answers elevated processes. Run as administrator."; return false; }
  return true;
}

// Whether the driver key of an adapter has an EDID override for a monitor
inline bool HasDriverOverride (adapter::Handle hAdapter, const std::wstring& pnp)
{
  const auto         id   = monitor::ParseId (pnp);
  const std::wstring path = adapter::DriverKey (hAdapter);
  HKEY               hKey = nullptr;
  if (! id || path.empty () || RegOpenKeyExW (HKEY_LOCAL_MACHINE, path.c_str (), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &hKey) != ERROR_SUCCESS) return false;

  const bool has = monitor::HasDriverOverride (hKey, *id);
  RegCloseKey (hKey);
  return has;
}

// What the driver was checked for
struct Session
{
  bool                   ask     = false;
  bool                   started = false;
  std::vector <uint64_t> checked;          // Adapters, whose ids change when their driver is restarted

  // Another driver may be running since a restart, so its file is checked again before anything is sent to it
  bool Allows (uint64_t adapterId, std::string& why)
  {
    if (std::find (checked.begin (), checked.end (), adapterId) != checked.end ()) return true;
    if (started && ! driver::Check ({ NV_ESC_MPO_DIAG, NV_MPO_DIAG_SIZE, NV_MPO_DIAG_VER }, why)) return false;
    checked.push_back (adapterId);
    return true;
  }
};

// Prints what does not change while this process is running
inline void Start (const QueryOptions& o, Run& run, Session& session, const char* application)
{
  const uint32_t ver = NvInit () ? NvDriverVersion () : 0;
  run.verified       = (ver == NV_VERIFIED_DRIVER);
  if (ver != 0) Append (run.driver, "%u.%02u", ver / 100, ver % 100);
  run.windows = WindowsBuild ();
  Say (o, std::string (application) + " " NVMPO_VERSION_STRING "\nNVIDIA driver " + (! run.driver.empty () ? run.driver : o.all ? "not found" : "unknown") + "\n" +
          (run.windows.empty () ? "" : "Windows build " + run.windows + "\n"));

  session.ask = CanAsk (o, run, ver);

  // Why NVIDIA's driver cannot be asked does not matter if it has no displays
  if (o.all && ActiveDisplays (false).empty ()) run.error.clear ();
}

// Returns true if all displays were answered for. What Windows reports is included for drivers that cannot be asked as well.
inline bool Collect (const QueryOptions& o, Run& run, Session& session)
{
  run.hasSettings  = true;
  run.settings     = ReadWindowsSettings ();
  run.displayPower = DisplayPowerState ();

  const std::string state = SettingsText (run.settings, run.displayPower);
  if (! state.empty ()) Say (o, "\n" + state);

  HMODULE hGdi = LoadLibraryExW (L"gdi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (! hGdi) { run.error = "D3DKMT is unavailable."; return false; }

  auto pOpen  = reinterpret_cast <KMTOpenAdapter_pfn>  (GetProcAddress (hGdi, "D3DKMTOpenAdapterFromGdiDisplayName"));
  auto pClose = reinterpret_cast <KMTCloseAdapter_pfn> (GetProcAddress (hGdi, "D3DKMTCloseAdapter"));
  auto pEsc   = reinterpret_cast <KMTEscape_pfn>       (GetProcAddress (hGdi, "D3DKMTEscape"));
  if (! pOpen || ! pClose || ! pEsc) { run.error = "D3DKMT is unavailable."; return false; }

  bool               allOk = true;
  std::vector <LUID> adapters; // Same order as run.gpus
  bool               orphan = false;

  for (const auto& disp : ActiveDisplays (o.all))
  {
    TargetInfo target;
    const bool haveTarget = GetTarget (disp.gdi, target);

    DEVMODEW mode = { };
    mode.dmSize = sizeof (mode);
    EnumDisplaySettingsW (disp.gdi.c_str (), ENUM_CURRENT_SETTINGS, &mode);

    Result res;
    res.name    = target.name.empty () ? "Unnamed display" : Utf8 (target.name);
    res.monitor = Utf8 (disp.monitor);
    res.device  = Utf8 (disp.gdi);
    res.width   = mode.dmPelsWidth;
    res.height  = mode.dmPelsHeight;
    res.refresh = mode.dmDisplayFrequency;
    res.target  = target.id;
    if (! o.quiet) res.details.fastest = monitor::FastestMode (disp.gdi); // Only printed, and lists all modes
    res.details.windowsOverride = monitor::HasWindowsOverride (target.devicePath);

    std::string text, windows;
    Append (text, "\n%s (%s, %s), %u x %u @ %u Hz\n", res.name.c_str (), res.monitor.c_str (), res.device.c_str (), res.width, res.height, res.refresh);

    KMT_OPENADAPTERFROMGDIDISPLAYNAME open = { };
    wcsncpy_s (open.DeviceName, disp.gdi.c_str (), _TRUNCATE);

    LONG st = 0;
    if (! haveTarget)                  res.error = "Windows did not report a target id.";
    else if ((st = pOpen (&open)) != 0) Append (res.error, "Opening the adapter failed: 0x%08lX", st);
    else
    {
      res.source  = open.VidPnSourceId;
      res.windows = QueryWindowsMpo (open.hAdapter, open.VidPnSourceId);
      res.details.driverOverride = disp.nvidia && HasDriverOverride (open.hAdapter, disp.monitor);

      size_t gpu = 0;
      while (gpu < adapters.size () && memcmp (&adapters [gpu], &open.AdapterLuid, sizeof (LUID)) != 0) gpu++;
      if (gpu == adapters.size ()) {
        adapters.push_back (open.AdapterLuid);
        run.gpus.emplace_back ();
        run.gpus.back ().name      = Utf8 (disp.gpu);
        run.gpus.back ().adapterId = adapter::Id (open.AdapterLuid);
        if (disp.nvidia) ReadRegistry (open.hAdapter, adapter::Id (open.AdapterLuid), run.gpus.back ());
      }
      res.gpu = static_cast <int> (gpu);
      if (o.verbose || o.dry) Append (text, "  VidPn source %u, target 0x%08X\n", res.source, res.target);

      std::string why;
      if      (! disp.nvidia) { } // Must not be sent anything
      else if (! session.ask) res.error = "The driver could not be asked.";
      else if (! session.Allows (adapter::Id (open.AdapterLuid), why)) res.error = "The driver was restarted and is not supported: " + why + ".";
      else if (! o.dry)
      {
        Buffer     buf = MakeRequest (target.id);
        KMT_ESCAPE esc = { };
        esc.hAdapter              = open.hAdapter;
        esc.Type                  = 0;
        esc.pPrivateDriverData    = buf.data ();
        esc.PrivateDriverDataSize = NV_MPO_DIAG_SIZE;

        st = pEsc (&esc);

        const bool answered = (st == 0 && Status (buf) == 1);
        if (o.verbose) Append (text, "  NTSTATUS 0x%08lX, driver status %d (%s)\n", st, Status (buf), StatusText (Status (buf)));

        if (! answered)
          // Windows does not copy the buffer back when the call fails, so the driver's own
          //   status is lost and every rejection looks the same.
          Append (res.error, "The driver rejected the request (0x%08lX, %s). Its packet format may differ in this version.", st, StatusText (Status (buf)));
        else
        {
          const Expected win = { res.source, res.target };
          res.answer = buf;
          if (Interpret (buf, &win, res)) text += Summary (res.report) + (o.verbose ? Details (res.report, buf) : "");

          if (o.dump)
          {
            // The display name keeps identical monitors apart
            const size_t       slash = disp.gdi.rfind (L'\\');
            const std::wstring path  = std::wstring (o.dump) + L"_" + disp.monitor + L"_" + disp.gdi.substr (slash + 1) + L".bin";
            FILE*              f     = nullptr;
            bool               saved = (_wfopen_s (&f, path.c_str (), L"wb") == 0 && f);
            if (saved) {
              saved = (fwrite (buf.data (), 1, buf.size (), f) == buf.size ());
              saved = (fclose (f) == 0) && saved;
            }
            text += (saved ? "  Saved " + Utf8 (path) : "  Could not write " + Utf8 (path) + ", does the folder exist?") + "\n";
          }
        }
      }

      if (res.hasReport) run.gpus [gpu].Add (res.report);
      else               run.gpus [gpu].complete = false;

      windows = monitor::Summary (res.details, { res.width, res.height, res.refresh }, res.hasReport ? &res.report : nullptr) +
                Summary (res.windows, res.hasReport ? &res.report : nullptr, o.verbose);

      KMT_CLOSEADAPTER close = { open.hAdapter };
      pClose (&close);
    }

    if (! res.error.empty ()) { text += "  " + res.error + "\n"; allOk = false; }
    text += windows;
    orphan |= (res.gpu < 0);
    Say (o, text);
    run.displays.push_back (res);
  }

  // A display that could not be matched with a GPU may belong to any of them
  for (auto& gpu : run.gpus) {
    if (orphan) gpu.complete = false;
    Say (o, Summary (gpu));
  }

  session.started = true;
  if (run.displays.empty () && run.error.empty ()) run.error = o.all ? "No active displays found." : "No active displays found on an NVIDIA GPU.";
  if (run.displays.empty ()) return false;
  return allOk;
}

