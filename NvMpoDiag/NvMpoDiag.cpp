// NvMpoDiag - Queries NVIDIA's display driver for why MPO is refused on a display.
//
// Uses an undocumented driver-private escape (0x06000013) that was reverse engineered
//   from nvlddmkm.sys 621.35. Other drivers are only contacted if their file shows that they
//   have the same command, and their answers are checked against what Windows reports.
//
// The kernel requires the calling process to be an elevated administrator.

#include "../Common/Adapter.h"
#include "DriverFile.h"
#include "Json.h"
#include "Monitor.h"
#include "Report.h"
#include "ReportFile.h"
#include "Version.h"
#include "Watch.h"
#include "WindowsMpo.h"

#include <algorithm>
#include <conio.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <io.h>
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
static NvQueryInterface_pfn g_NvQuery = nullptr;

template <typename T> static T NvFn (uint32_t id)
{
  return g_NvQuery ? reinterpret_cast <T> (g_NvQuery (id)) : nullptr;
}

static bool NvInit (void)
{
  HMODULE hMod = LoadLibraryExW (L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (! hMod) return false;
  g_NvQuery  = reinterpret_cast <NvQueryInterface_pfn> (GetProcAddress (hMod, "nvapi_QueryInterface"));
  auto pInit = NvFn <int (__cdecl *)(void)> (0x0150E828);
  return pInit && pInit () == 0;
}

static uint32_t NvDriverVersion (void)
{
  auto pGet = NvFn <int (__cdecl *)(uint32_t*, char*)> (0x2926AAAD);
  uint32_t ver = 0;
  char     branch [64] = { };
  return (pGet && pGet (&ver, branch) == 0) ? ver : 0;
}

struct TargetInfo { uint32_t id = 0; std::wstring name, devicePath; };

// VidPn target id and friendly name of the display driven by a GDI device name
static bool GetTarget (const std::wstring& gdi, TargetInfo& out)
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
static bool IsElevated (void)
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
static std::string WindowsBuild (void)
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

struct Display { std::wstring gdi, monitor, gpu; };

static std::vector <Display> NvidiaDisplays (void)
{
  std::vector <Display> out;

  for (DWORD i = 0; ; i++) {
    DISPLAY_DEVICEW dd = { };
    dd.cb = sizeof (dd);
    if (! EnumDisplayDevicesW (nullptr, i, &dd, 0)) break;
    if (! (dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
    if (! wcsstr (dd.DeviceID, L"VEN_10DE"))                    continue;

    DISPLAY_DEVICEW mon = { };
    mon.cb = sizeof (mon);
    EnumDisplayDevicesW (dd.DeviceName, 0, &mon, 0);

    std::wstring id = mon.DeviceID;                  // MONITOR\GSM84CD\{...}\0007
    const size_t a  = id.find (L'\\');
    if (a != std::wstring::npos) {
      const size_t b = id.find (L'\\', a + 1);
      id = id.substr (a + 1, b == std::wstring::npos ? b : b - a - 1);
    }
    out.push_back ({ dd.DeviceName, id, dd.DeviceString });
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
static std::string Utf8 (const std::wstring& w)
{
  if (w.empty ()) return "";
  const int n = WideCharToMultiByte (CP_UTF8, 0, w.c_str (), static_cast <int> (w.size ()), nullptr, 0, nullptr, nullptr);
  std::string s (n > 0 ? static_cast <size_t> (n) : 0, '\0');
  if (n > 0) WideCharToMultiByte (CP_UTF8, 0, w.c_str (), static_cast <int> (w.size ()), &s [0], n, nullptr, nullptr);
  return s;
}

struct Options
{
  bool           dry = false, verbose = false, json = false, watch = false;
  bool           quiet = false;           // Not an option of the user
  std::string   *capture = nullptr;       // Text is added to this as well
  const wchar_t *dump = nullptr, *load = nullptr, *output = nullptr, *report = nullptr;
};

static bool ParseOptions (int argc, wchar_t** argv, Options& o)
{
  for (int i = 1; i < argc; i++)
  {
    const bool more = (i + 1 < argc);
    if      (! wcscmp (argv [i], L"--verbose"))        o.verbose = true;
    else if (! wcscmp (argv [i], L"--dry-run"))        o.dry     = true; // Resolve everything, send nothing
    else if (! wcscmp (argv [i], L"--json"))           o.json    = true;
    else if (! wcscmp (argv [i], L"--watch"))          o.watch   = true;
    else if (! wcscmp (argv [i], L"--output") && more) o.output  = argv [++i];
    else if (! wcscmp (argv [i], L"--report") && more) o.report  = argv [++i];
    else if (! wcscmp (argv [i], L"--dump")   && more) o.dump    = argv [++i];
    else if (! wcscmp (argv [i], L"--load")   && more) o.load    = argv [++i];
    else return false;
  }
  if (o.watch  && (o.json || o.dry || o.dump || o.load || o.report)) return false;
  if (o.report && (o.json || o.dry || o.load))                       return false;
  if (o.report) o.verbose = true;
  return ! o.output || o.json;
}

static void PrintUsage (void)
{
  printf ("NvMpoDiag %s\n\nUsage: NvMpoDiag [options]\n\n"
          "  --verbose        Also print the individual fields\n"
          "  --watch          Print what changes, until Ctrl+C is pressed\n"
          "  --json           Print JSON instead of text\n"
          "  --output <file>  Write the JSON to a new file instead\n"
          "  --report <file>  Also write everything to a new file, for bug reports\n"
          "  --dump <prefix>  Save the raw answers as <prefix>_<monitor>_<display>.bin\n"
          "  --load <file>    Print answers saved by --dump or --report, without contacting the driver\n"
          "  --dry-run        Resolve the displays but send nothing to the driver\n", NVMPO_VERSION_STRING);
}

// Returns true if there is a report
static bool Interpret (const Buffer& buf, const Expected* win, Result& out)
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
static void Say (const Options& o, const std::string& text)
{
  if (o.capture && ! o.quiet) *o.capture += text;
  if (! o.json && ! o.quiet) fwrite (text.data (), 1, text.size (), stdout);
}

static bool LoadAnswer (const Options& o, Run& run, const Buffer& buf)
{
  Result res;
  res.target   = At <uint32_t> (buf, 0x38);
  const bool ok = Interpret (buf, nullptr, res);
  res.source   = res.report.source;

  Append (res.device, "Target 0x%08X", res.target);
  Say (o, "\n" + res.device + "\n");
  if (ok)
  {
    // Other displays of the GPU are not a part of the file
    Gpu gpu;
    gpu.complete = false;
    gpu.Add (res.report);
    res.gpu = static_cast <int> (run.gpus.size ());
    run.gpus.push_back (gpu);

    Say (o, Summary (res.report) + (o.verbose ? Details (res.report, buf) : "") + Summary (gpu));
  }
  else Say (o, "  " + res.error + "\n");

  run.displays.push_back (res);
  return ok;
}

static bool LoadFile (const Options& o, Run& run)
{
  Buffer buf (reportfile::kMaxSize + 1, 0);

  FILE* f = nullptr;
  if (_wfopen_s (&f, o.load, L"rb") != 0 || ! f) { run.error = "Could not open " + Utf8 (o.load); return false; }
  buf.resize (fread (buf.data (), 1, buf.size (), f));
  fclose (f);

  std::vector <Buffer> answers;
  const std::string    text (buf.begin (), buf.end ());

  if (reportfile::IsReport (text) && buf.size () <= reportfile::kMaxSize)
  {
    if (! reportfile::ToAnswers (text, answers)) { run.error = Utf8 (o.load) + " is damaged.";      return false; }
    if (answers.empty ())                        { run.error = Utf8 (o.load) + " has no answers.";  return false; }
  }
  else answers.push_back (buf);

  for (const auto& a : answers)
    if (! IsSavedAnswer (a)) { run.error = Utf8 (o.load) + " is not a saved answer."; return false; }

  bool ok = true;
  Say (o, Utf8 (o.load) + "\n");
  for (const auto& a : answers) ok = LoadAnswer (o, run, a) && ok;
  return ok;
}

// The MPO values in the driver key of an adapter
static void ReadRegistry (adapter::Handle hAdapter, uint64_t adapterId, Gpu& out)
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
static bool CanAsk (const Options& o, Run& run, uint32_t ver)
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
static bool HasDriverOverride (adapter::Handle hAdapter, const std::wstring& pnp)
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
static void Start (const Options& o, Run& run, Session& session)
{
  const uint32_t ver = NvInit () ? NvDriverVersion () : 0;
  run.verified       = (ver == NV_VERIFIED_DRIVER);
  if (ver != 0) Append (run.driver, "%u.%02u", ver / 100, ver % 100);
  run.windows = WindowsBuild ();
  Say (o, "NvMpoDiag " NVMPO_VERSION_STRING "\nNVIDIA driver " + (run.driver.empty () ? "unknown" : run.driver) + "\n" +
          (run.windows.empty () ? "" : "Windows build " + run.windows + "\n"));

  session.ask = CanAsk (o, run, ver);
}

// Returns true if all displays were answered for. What Windows reports is included for drivers that cannot be asked as well.
static bool Collect (const Options& o, Run& run, Session& session)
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

  bool               allOk = session.ask;
  std::vector <LUID> adapters; // Same order as run.gpus
  bool               orphan = false;

  for (const auto& disp : NvidiaDisplays ())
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
    res.details.fastest         = monitor::FastestMode (disp.gdi);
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
      res.details.driverOverride = HasDriverOverride (open.hAdapter, disp.monitor);

      size_t gpu = 0;
      while (gpu < adapters.size () && memcmp (&adapters [gpu], &open.AdapterLuid, sizeof (LUID)) != 0) gpu++;
      if (gpu == adapters.size ()) {
        adapters.push_back (open.AdapterLuid);
        run.gpus.emplace_back ();
        run.gpus.back ().name      = Utf8 (disp.gpu);
        run.gpus.back ().adapterId = adapter::Id (open.AdapterLuid);
        ReadRegistry (open.hAdapter, adapter::Id (open.AdapterLuid), run.gpus.back ());
      }
      res.gpu = static_cast <int> (gpu);
      if (o.verbose || o.dry) Append (text, "  VidPn source %u, target 0x%08X\n", res.source, res.target);

      std::string why;
      if (! session.ask) res.error = "The driver could not be asked.";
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
  if (run.displays.empty () && run.error.empty ()) run.error = "No active displays found on an NVIDIA GPU.";
  if (run.displays.empty ()) return false;
  return allOk;
}

static HANDLE g_stop = nullptr;

static BOOL WINAPI OnConsoleControl (DWORD type)
{
  if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) return FALSE;
  SetEvent (g_stop);
  return TRUE;
}

// Prints changes until it is stopped
static void Watch (const Options& options, Run run, Session& session)
{
  g_stop = CreateEventW (nullptr, TRUE, FALSE, nullptr);
  if (! g_stop || ! SetConsoleCtrlHandler (OnConsoleControl, TRUE)) { Say (options, "\nWatching is unavailable.\n"); return; }
  Say (options, "\nWatching for changes every second. Press Ctrl+C to stop.\n");

  Options quiet = options;
  quiet.quiet   = true;

  // Of the first run, and not a part of those that follow
  const std::string reason = session.ask ? "" : run.error;

  while (WaitForSingleObject (g_stop, 1000) == WAIT_TIMEOUT)
  {
    Run now;
    now.error = reason;
    Collect (quiet, now, session);

    const std::string changes = watch::Changes (run, now);
    if (! changes.empty ())
    {
      SYSTEMTIME  t = { };
      std::string stamp;
      GetLocalTime (&t);
      Append (stamp, "\n[%02u:%02u:%02u]\n", t.wHour, t.wMinute, t.wSecond);
      Say (options, stamp + changes);
    }
    run = now;
  }
  Say (options, "\nStopped.\n");
}

// The file must not exist, so that nothing can be overwritten by this elevated process
static bool WriteNew (const wchar_t* path, const std::string& text)
{
  HANDLE h = CreateFileW (path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;

  DWORD done = 0;
  const bool ok = WriteFile (h, text.data (), static_cast <DWORD> (text.size ()), &done, nullptr) && done == text.size ();
  CloseHandle (h);
  return ok;
}

static bool WriteReport (const Options& o, const Run& run, const std::string& text)
{
  std::string s = std::string (reportfile::kHeader) + "\n\n" + text + "\n--- JSON ---\n" + ToJson (run);
  for (const auto& d : run.displays)
    if (! d.answer.empty ()) s += reportfile::FromAnswer (d.device, d.answer);

  const bool ok = WriteNew (o.report, s);
  printf ("\n%s %s%s\n", ok ? "Saved" : "Could not write", Utf8 (o.report).c_str (), ok ? "" : ", does it exist already?");
  return ok;
}

int wmain (int argc, wchar_t** argv)
{
  PauseOnExit pause;
  Options     o;

  if (! ParseOptions (argc, argv, o)) { PrintUsage (); return 2; }

  setvbuf (stdout, nullptr, _IONBF, 0);
  SetConsoleOutputCP (CP_UTF8);

  std::string captured;
  if (o.report) o.capture = &captured;

  Run run;
  run.version    = NVMPO_VERSION_STRING;
  Session session;
  if (! o.load) Start (o, run, session);
  const bool ok  = o.load ? LoadFile (o, run) : Collect (o, run, session);
  pause.enabled  = ! o.json;

  if (! o.json)
  {
    if (! run.error.empty ()) Say (o, (run.displays.empty () ? "" : "\n") + run.error + "\n");
    if (o.report && ! WriteReport (o, run, captured)) return 3;
    if (o.watch) { Watch (o, run, session); pause.enabled = false; }
    return ok ? 0 : 1;
  }

  const std::string json = ToJson (run);
  if (o.output) return WriteNew (o.output, json) ? (ok ? 0 : 1) : 3;

  _setmode (_fileno (stdout), _O_BINARY);
  fwrite (json.data (), 1, json.size (), stdout);
  return ok ? 0 : 1;
}
