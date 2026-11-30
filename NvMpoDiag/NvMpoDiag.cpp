// NvMpoDiag - Queries NVIDIA's display driver for why MPO is refused on a display.
//
// Uses an undocumented driver-private escape (0x06000013) that was reverse engineered
//   from nvlddmkm.sys 621.35. Everything here may change in any other driver version.
//
// The kernel requires the calling process to be an elevated administrator.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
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
// The escape packet
// ---------------------------------------------------------------------------
constexpr uint32_t NV_ESC_MAGIC       = 0x4E564441; // NVDA
constexpr uint32_t NV_ESC_VERSION     = 0x00010002; // Kernel checks the high word (1)
constexpr uint32_t NV_ESC_TAG_ANY     = 0x4E562A2A; // NV**
constexpr uint32_t NV_ESC_MPO_DIAG    = 0x06000013;
constexpr uint32_t NV_MPO_DIAG_SIZE   = 0xAAAF;     // Kernel requires this exact size
constexpr uint32_t NV_MPO_DIAG_VER    = 5;          // Kernel requires this exact version
constexpr uint32_t NV_ANALYZED_DRIVER = 62135;

#pragma pack(push, 1)
struct NV_MPO_DIAG_REQUEST {
  uint32_t magic;        // 00
  uint32_t version;      // 04
  uint32_t size;         // 08
  uint32_t tag;          // 0C
  uint32_t command;      // 10
  uint32_t reserved [6]; // 14
  int32_t  status;       // 2C   Out: 1 = success, negative = failure
  uint32_t diagVersion;  // 30
  uint32_t idType;       // 34   0 = kernel allocation handle, 1 = display
  uint32_t displayId;    // 38   For type 1, the id the driver stores for the display
};
#pragma pack(pop)
static_assert (sizeof (NV_MPO_DIAG_REQUEST) == 0x3C, "Unexpected packing");

struct Reason { uint32_t bit; const char* text; };

// The text is an interpretation of the code setting each bit, not NVIDIA's names.
static const Reason kReasons [] = {
  { 0x001, "Driver-internal request (code 0x00)" },
  { 0x002, "Driver-internal request (code 0x01)" },
  { 0x004, "Driver-internal request (code 0x02)" },
  { 0x008, "Driver-internal request (code 0x03)" },
  { 0x020, "Two special display lists are both in use, purpose unknown (code 0x04)" },
  { 0x040, "Output mode check: color format, bit depth or timing (code 0x10)" },
  { 0x080, "Display is driven as a group of outputs/heads (code 0x11, seen with an LG TV in 165 Hz mode)" },
  { 0x100, "Unidentified (code 0x12)" },
  { 0x200, "Desktop or output color depth above the allowed limit (code 0x13)" },
  { 0x400, "Hardware-specific restriction (code 0x14)" },
  { 0x800, "Special monitor type on an older WDDM version (code 0x15)" },
};

// Validation results seen in the driver's escape front-end
static const char* StatusText (int32_t s)
{
  switch (s) {
    case   1: return "Success";
    case   0: return "No status written";
    case  -1: return "Failed (display inactive, or a query failed)";
    case  -2: return "Bad signature";
    case  -3: return "Bad header version";
    case  -4: return "Bad header size";
    case  -5: return "Unknown tag";
    case -10: return "Command not supported by this driver";
    case -11: return "Wrong tag for this command";
    case -12: return "Wrong packet size, the structure differs in this driver";
    case -14: return "Rejected version or display id";
    case -16: return "Access denied, not elevated";
    default:  return "Unknown status";
  }
}

// ---------------------------------------------------------------------------
// NVAPI (only used to resolve the display id and driver version)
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

static bool NvDisplayId (const char* name, uint32_t& id)
{
  auto pGet = NvFn <int (__cdecl *)(const char*, uint32_t*)> (0xAE457190);
  return pGet && pGet (name, &id) == 0;
}

struct TargetInfo { uint32_t id = 0; std::wstring name; };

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
      out.name = target.monitorFriendlyDeviceName;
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

struct Display { std::wstring gdi; std::wstring monitor; };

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
    out.push_back ({ dd.DeviceName, id });
  }
  return out;
}

template <typename T> static T At (const std::vector <uint8_t>& b, size_t off)
{
  T v { };
  if (off + sizeof (T) <= b.size ()) memcpy (&v, b.data () + off, sizeof (T));
  return v;
}

static void PrintReport (const std::vector <uint8_t>& b)
{
  const uint32_t planes  = At <uint32_t> (b, 0x44);
  const uint32_t reasons = At <uint32_t> (b, 0x4E);

  printf ("  Source                     : %u\n", At <uint32_t> (b, 0x3C));
  printf ("  Hardware planes (uncapped) : %u\n", At <uint32_t> (b, 0x40));
  printf ("  Planes on this display     : %u\n", planes);
  printf ("  Refusal bits               : 0x%08X\n", reasons);

  for (const auto& r : kReasons)
    if (reasons & r.bit) printf ("    - %s\n", r.text);

  if (reasons == 0)
  {
    if (planes > 1) printf ("    (none)\n");
    else            printf ("    (none reported although MPO is off; the driver does not export codes 0x05 to\n"
                            "     0x0F, 0x16 (reference color mode) or 0x17 (blanking, or another gate))\n");
  }

  // Per-plane data of the last flip, rectangles are left/top/right/bottom.
  //   A plane can be part of the flip yet have nothing to show (empty rectangles).
  struct Plane { uint32_t slot; int32_t v [13]; bool empty; };
  std::vector <Plane> flip;
  uint32_t            nVisible = 0;

  for (uint32_t i = 0; i < 16; i++)
  {
    Plane p    = { };
    p.slot     = i;
    p.empty    = true;
    bool known = false;
    for (int k = 0; k < 13; k++)
    {
      p.v [k] = At <int32_t> (b, 0xA74F + i * 0x34ull + k * 4ull);
      known  |= (p.v [k] != 0);
      if (k > 0 && p.v [k] != 0) p.empty = false;
    }
    if (! known) continue;
    flip.push_back (p);
    if (! p.empty) nVisible++;
  }

  printf ("  Planes in the last flip    : %u, %u with content\n", At <uint32_t> (b, 0xA74B), nVisible);

  for (const auto& p : flip)
  {
    if (p.empty) printf ("    Plane %-2u id %d, empty\n", p.slot, p.v [0]);
    else         printf ("    Plane %-2u id %d, rects (%d,%d,%d,%d) (%d,%d,%d,%d) (%d,%d,%d,%d)\n", p.slot, p.v [0],
                         p.v [1], p.v [2], p.v [3], p.v [4], p.v [5], p.v [6], p.v [7], p.v [8], p.v [9], p.v [10], p.v [11], p.v [12]);
  }
  const uint32_t nOut = At <uint32_t> (b, 0x616);
  for (uint32_t i = 0; i < nOut && i < 64; i++)
  {
    const size_t o = 0x61A + i * 0x284ull;
    // The format code disagrees with NVAPI on some displays, so it is left undecoded
    printf ("  Output %-2u                  : id 0x%08X, raw format code %u, driver pipes %u\n", i,
            At <uint32_t> (b, o + 0x258), At <uint32_t> (b, o + 0x250), At <uint32_t> (b, o + 0x0D));
  }
  if (nOut > 1) printf ("    The driver is using %u outputs for this one display\n", nOut);

  // Unidentified fields, printed so that runs can be compared
  printf ("  Raw 48/4C/4D               : %u / %u / %u\n", At <uint32_t> (b, 0x48), b [0x4C], b [0x4D]);
}

// Keeps the window open if this process is the only one using the console, i.e. when
//   launched from Explorer or through the UAC prompt.
struct PauseOnExit
{
  ~PauseOnExit (void)
  {
    DWORD pids [2] = { }, mode = 0;
    if (GetConsoleProcessList (pids, 2) != 1)                             return;
    if (! GetConsoleMode (GetStdHandle (STD_OUTPUT_HANDLE), &mode))       return;
    printf ("\nPress any key to exit . . .\n");
    (void)_getwch ();
  }
};

static int Run (int argc, wchar_t** argv)
{
  bool force = false, dry = false;
  const wchar_t* dump = nullptr;

  for (int i = 1; i < argc; i++)
  {
    if      (! wcscmp (argv [i], L"--force"))      force = true;
    else if (! wcscmp (argv [i], L"--dry-run"))    dry   = true; // Resolve everything, send nothing
    else if (! wcscmp (argv [i], L"--dump") && i + 1 < argc) dump = argv [++i];
    else {
      printf ("Usage: NvMpoDiag [options]\n\n"
              "  --dump <prefix>  Save the raw answers as <prefix>_<monitor>.bin\n"
              "  --force          Run on a driver version that has not been analyzed\n"
              "  --dry-run        Resolve the displays but send nothing to the driver\n");
      return 2;
    }
  }

  setvbuf (stdout, nullptr, _IONBF, 0);

  if (! NvInit ()) { printf ("NVAPI is unavailable.\n"); return 1; }

  const uint32_t ver      = NvDriverVersion ();
  const bool     elevated = IsElevated ();
  printf ("NVIDIA driver %u.%02u, process is %selevated\n", ver / 100, ver % 100, elevated ? "" : "not ");

  if (ver != NV_ANALYZED_DRIVER && ! force) {
    printf ("Only analyzed on %u.%02u. Use --force to try anyway.\n", NV_ANALYZED_DRIVER / 100, NV_ANALYZED_DRIVER % 100);
    return 1;
  }

  if (! dry && ! elevated) {
    printf ("The driver only answers elevated processes. Run as administrator.\n");
    return 1;
  }

  HMODULE hGdi = LoadLibraryExW (L"gdi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (! hGdi) return 1;

  auto pOpen  = reinterpret_cast <KMTOpenAdapter_pfn>  (GetProcAddress (hGdi, "D3DKMTOpenAdapterFromGdiDisplayName"));
  auto pClose = reinterpret_cast <KMTCloseAdapter_pfn> (GetProcAddress (hGdi, "D3DKMTCloseAdapter"));
  auto pEsc   = reinterpret_cast <KMTEscape_pfn>       (GetProcAddress (hGdi, "D3DKMTEscape"));
  if (! pOpen || ! pClose || ! pEsc) { printf ("D3DKMT is unavailable.\n"); return 1; }

  int  failures = 0;
  bool any      = false;

  for (const auto& disp : NvidiaDisplays ())
  {
    any = true;
    char nameA [64] = { };
    WideCharToMultiByte (CP_ACP, 0, disp.gdi.c_str (), -1, nameA, sizeof (nameA) - 1, nullptr, nullptr);
    TargetInfo target;
    const bool haveTarget = GetTarget (disp.gdi, target);

    DEVMODEW mode = { };
    mode.dmSize = sizeof (mode);
    EnumDisplaySettingsW (disp.gdi.c_str (), ENUM_CURRENT_SETTINGS, &mode);

    printf ("\n%ls (%ls, %s)\n", target.name.empty () ? L"Unnamed display" : target.name.c_str (), disp.monitor.c_str (), nameA);
    printf ("  Mode (Windows)             : %lu x %lu @ %lu Hz\n", mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency);

    // The driver keys this on the VidPn target id (confirmed), the NVAPI id is a fallback.
    //   Ids it does not recognize are rejected before anything else happens.
    uint32_t   nvid     = 0;
    const bool haveNvId = NvDisplayId (nameA, nvid);

    struct Candidate { const char* name; uint32_t id; };
    std::vector <Candidate> candidates;
    if (haveTarget)        candidates.push_back ({ "VidPn target id",  target.id });
    if (haveNvId && nvid)  candidates.push_back ({ "NVAPI display id", nvid   });
    KMT_OPENADAPTERFROMGDIDISPLAYNAME open = { };
    wcsncpy_s (open.DeviceName, disp.gdi.c_str (), _TRUNCATE);
    LONG st = pOpen (&open);
    if (st != 0) { printf ("  Opening the adapter failed: 0x%08lX\n", st); failures++; continue; }

    printf ("  VidPn source %u, target 0x%08X, NVAPI display id 0x%08X\n", open.VidPnSourceId, target.id, nvid);

    bool answered = dry;

    for (const auto& cand : candidates)
    {
      if (answered) break;

      std::vector <uint8_t> buf (NV_MPO_DIAG_SIZE, 0);

      NV_MPO_DIAG_REQUEST req = { };
      req.magic       = NV_ESC_MAGIC;
      req.version     = NV_ESC_VERSION;
      req.size        = NV_MPO_DIAG_SIZE;
      req.tag         = NV_ESC_TAG_ANY;
      req.command     = NV_ESC_MPO_DIAG;
      req.diagVersion = NV_MPO_DIAG_VER;
      req.idType      = 1;
      req.displayId   = cand.id;
      memcpy (buf.data (), &req, sizeof (req));

      KMT_ESCAPE esc = { };
      esc.hAdapter              = open.hAdapter;
      esc.Type                  = 0;
      esc.pPrivateDriverData    = buf.data ();
      esc.PrivateDriverDataSize = NV_MPO_DIAG_SIZE;

      st = pEsc (&esc);

      const int32_t status = At <int32_t> (buf, 0x2C);
      printf ("  %s: NTSTATUS 0x%08lX, driver status %d (%s)\n", cand.name, st, status, StatusText (status));

      if (st != 0 || status != 1) continue;

      answered = true;
      PrintReport (buf);
      if (dump)
      {
        const std::wstring path = std::wstring (dump) + L"_" + disp.monitor + L".bin";
        FILE* f = nullptr;
        if (_wfopen_s (&f, path.c_str (), L"wb") == 0 && f) {
          fwrite (buf.data (), 1, buf.size (), f);
          fclose (f);
          printf ("  Saved %ls\n", path.c_str ());
        }
        else printf ("  Could not write %ls, does the folder exist?\n", path.c_str ());
      }
    }

    if (! answered)
    {
      // Windows does not copy the buffer back when the call fails, so the driver's own
      //   status is lost and every rejection looks the same.
      failures++;
      printf ("  The driver rejected the request. The cause is %s.\n", elevated ?
              "an unrecognized display id, or a packet/version mismatch" : "most likely that this process is not elevated");
    }

    KMT_CLOSEADAPTER close = { open.hAdapter };
    pClose (&close);
  }

  if (! any) { printf ("\nNo active displays found on an NVIDIA GPU.\n"); return 1; }

  return failures ? 1 : 0;
}

int wmain (int argc, wchar_t** argv)
{
  PauseOnExit pause;
  return Run (argc, argv);
}
