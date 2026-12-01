// What Windows reports about MPO, which is also what dxdiag shows.
//
// This does not depend on the private interface of the driver, so it is available for all drivers.

#pragma once

#include "Report.h"

#include <windows.h>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

struct WindowsMpo
{
  // Bits of D3DKMT_MULTIPLANE_OVERLAY_CAPS
  enum : uint32_t {
    Rotation = 0x001, RotationNoIFlip = 0x002, VerticalFlip = 0x004, HorizontalFlip = 0x008, StretchRGB  = 0x010, StretchYUV = 0x020,
    Bilinear = 0x040, HighFilter      = 0x080, Shared       = 0x100, Immediate      = 0x200, Plane0Virtual = 0x400, Mpo3     = 0x800
  };

  bool     known  = false;
  uint32_t planes = 0;  // Of the display
  uint32_t rgb    = 0;  // NVIDIA 621.35 reports the planes beyond the first of each display for these two, summed over all
  uint32_t yuv    = 0;  //   displays of the card, instead of those of the display. They do not stand for separate planes.
  uint32_t caps   = 0;
  float    stretch = 0, shrink = 0;
};

// Layout of D3DKMT_GET_MULTIPLANE_OVERLAY_CAPS
struct KmtOverlayCaps { UINT hAdapter, source, planes, rgb, yuv, caps; float stretch, shrink; };
static_assert (sizeof (KmtOverlayCaps) == 32, "Unexpected packing");

inline WindowsMpo QueryWindowsMpo (UINT hAdapter, UINT source)
{
  WindowsMpo out;
  HMODULE    hGdi = LoadLibraryExW (L"gdi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  auto       pGet = hGdi ? reinterpret_cast <LONG (APIENTRY *)(KmtOverlayCaps*)> (reinterpret_cast <void*> (GetProcAddress (hGdi, "D3DKMTGetMultiPlaneOverlayCaps"))) : nullptr;

  KmtOverlayCaps c = { };
  c.hAdapter = hAdapter;
  c.source   = source;
  if (! pGet || pGet (&c) != 0) return out;

  out.known = true;
  out.planes  = c.planes;  out.rgb    = c.rgb;    out.yuv = c.yuv; out.caps = c.caps;
  out.stretch = c.stretch; out.shrink = c.shrink;
  return out;
}

// The names, conditions and, where known, the order are those of dxdiag
inline std::vector <const char*> CapNames (const WindowsMpo& w)
{
  std::vector <const char*> out;
  auto Cap = [&](bool on, const char* name) { if (on) out.push_back (name); };
  auto Bit = [&](uint32_t bit) { return (w.caps & bit) != 0; };

  Cap (w.rgb > 1,                                "RGB");
  Cap (w.yuv > 0,                                "YUV");
  Cap (Bit (WindowsMpo::Rotation),               "ROTATION");
  Cap (Bit (WindowsMpo::RotationNoIFlip),        "ROTATION_WITHOUT_INDEPENDENT_FLIP");
  Cap (Bit (WindowsMpo::VerticalFlip),           "VERTICAL_FLIP");
  Cap (Bit (WindowsMpo::HorizontalFlip),         "HORIZONTAL_FLIP");
  Cap (Bit (WindowsMpo::Bilinear),               "BILINEAR");
  Cap (Bit (WindowsMpo::HighFilter),             "HIGH_FILTER");
  Cap (Bit (WindowsMpo::StretchYUV) && w.yuv > 0, "STRETCH_YUV");
  Cap (Bit (WindowsMpo::StretchRGB) && w.rgb > 1, "STRETCH_RGB");
  Cap (Bit (WindowsMpo::Shared),                 "SHARED");
  Cap (Bit (WindowsMpo::Immediate),              "IMMEDIATE");
  Cap (Bit (WindowsMpo::Plane0Virtual),          "PLANE0_FOR_VIRTUAL_MODE_ONLY");
  Cap (Bit (WindowsMpo::Mpo3),                   "MPO3");
  return out;
}

// The report is null if the driver was not asked
inline std::string Summary (const WindowsMpo& w, const Report* r, bool verbose)
{
  std::string s;
  if (! w.known) return "  Windows did not report its MPO capabilities\n";

  if (w.planes > 1)
  {
    Append (s, "  Windows reports %u planes, scaled %.3fx to %.3fx\n    ", w.planes, w.shrink, w.stretch);
    bool first = true;
    for (const char* name : CapNames (w)) { s += (first ? "" : ", "); s += name; first = false; }
    s += (first ? "No capabilities\n" : "\n");
  }
  else s += "  Windows reports no MPO\n";

  if (r && (w.planes > 1) != (r->planes > 1))
    s += (r->planes > 1) ? "    The driver offers MPO, so it may be turned off in Windows.\n"
                         : "    The driver does not offer MPO, so one of the two answers may be wrong or out of date.\n";
  else if (r && w.planes > 1 && w.planes != r->planes)
    s += "    That is not what the driver offers, so one of the two answers may be wrong or out of date.\n";

  if (verbose)
  {
    Append (s, "    Raw: %u planes, %u RGB, %u YUV, capabilities 0x%08X\n", w.planes, w.rgb, w.yuv, w.caps);
    if (r && r->extraKnown && (w.caps & WindowsMpo::Shared) && w.rgb == r->extra && w.yuv == r->extra)
      s += "    The RGB and YUV counts match the planes beyond the first of each display, for all displays together.\n";
  }
  return s;
}

// ---------------------------------------------------------------------------
// Settings of Windows that turn MPO off
// ---------------------------------------------------------------------------
struct WindowsSettings
{
  std::optional <uint32_t> disableOverlays;  // Graphics kernel, which reads it when a graphics card starts. Not 0 is off.

  // Desktop Window Manager, which reads it when it starts. From dwmcore.dll 10.0.26100.9974:
  //   >= 1 tints the areas of overlays, >= 4 also assumes that the driver supports all overlays instead of asking it,
  //   and 5 treats all displays as having a single plane. What the graphics kernel reports is not affected.
  std::optional <uint32_t> overlayTestMode;

  bool KernelOff (void) const { return disableOverlays.value_or (0) != 0; }
  bool DwmOff    (void) const { return overlayTestMode.value_or (0) == 5; } // Not a set of bits
  bool MpoOff    (void) const { return KernelOff () || DwmOff (); }
};

inline std::optional <uint32_t> ReadDword (HKEY root, const wchar_t* path, const wchar_t* name)
{
  DWORD v = 0, cb = sizeof (v);
  if (RegGetValueW (root, path, name, RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, nullptr, &v, &cb) != ERROR_SUCCESS) return std::nullopt;
  return v;
}

inline WindowsSettings ReadWindowsSettings (void)
{
  WindowsSettings s;
  s.disableOverlays = ReadDword (HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers", L"DisableOverlays");
  s.overlayTestMode = ReadDword (HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\Dwm",                   L"OverlayTestMode");
  return s;
}

// ---------------------------------------------------------------------------
// Displays that were turned off by Windows do not have MPO
// ---------------------------------------------------------------------------
struct PowerState
{
  HANDLE       hEvent = nullptr;
  volatile LONG value = -1;   // 0 = off, 1 = on, 2 = dimmed

  static ULONG CALLBACK Changed (PVOID context, ULONG type, PVOID setting)
  {
    auto p    = static_cast <PowerState*> (context);
    auto data = static_cast <POWERBROADCAST_SETTING*> (setting);
    if (type == PBT_POWERSETTINGCHANGE && data && data->DataLength >= sizeof (DWORD))
    {
      DWORD v = 0;
      memcpy (&v, data->Data, sizeof (v));
      InterlockedExchange (&p->value, static_cast <LONG> (v));
      SetEvent (p->hEvent);
    }
    return 0;
  }
};

// Empty if unknown
inline std::optional <uint32_t> DisplayPowerState (void)
{
  // GUID_CONSOLE_DISPLAY_STATE
  static const GUID kState = { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };

  struct Subscribe { ULONG (CALLBACK *callback)(PVOID, ULONG, PVOID); PVOID context; };  // DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS

  HMODULE hPower = LoadLibraryExW (L"powrprof.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (! hPower) return std::nullopt;
  auto pRegister   = reinterpret_cast <DWORD (WINAPI *)(const GUID*, DWORD, HANDLE, PVOID*)> (reinterpret_cast <void*> (GetProcAddress (hPower, "PowerSettingRegisterNotification")));
  auto pUnregister = reinterpret_cast <DWORD (WINAPI *)(PVOID)>                              (reinterpret_cast <void*> (GetProcAddress (hPower, "PowerSettingUnregisterNotification")));
  if (! pRegister || ! pUnregister) return std::nullopt;

  PowerState state;
  state.hEvent = CreateEventW (nullptr, TRUE, FALSE, nullptr);
  if (! state.hEvent) return std::nullopt;

  // The current state is sent on registration. Unregistering waits for callbacks that are running.
  Subscribe  params  = { PowerState::Changed, &state };
  PVOID      hNotify = nullptr;
  if (pRegister (&kState, 2 /* DEVICE_NOTIFY_CALLBACK */, &params, &hNotify) == ERROR_SUCCESS)
  {
    WaitForSingleObject (state.hEvent, 1000);
    pUnregister (hNotify);
  }
  CloseHandle (state.hEvent);

  if (state.value < 0) return std::nullopt;
  return static_cast <uint32_t> (state.value);
}

inline std::string SettingsText (const WindowsSettings& s, const std::optional <uint32_t>& power)
{
  std::string out;
  if (s.KernelOff ()) Append (out, "MPO is turned off in Windows: DisableOverlays is %u (GraphicsDrivers key)\n", *s.disableOverlays);
  if (s.DwmOff    ()) Append (out, "MPO is turned off in Windows: OverlayTestMode is %u (Dwm key)\n",             *s.overlayTestMode);
  else if (s.overlayTestMode.value_or (0) != 0)
    Append (out, "OverlayTestMode is %u (Dwm key), which tints overlays%s but does not turn off MPO\n", *s.overlayTestMode,
            *s.overlayTestMode >= 4 ? " and skips the driver's checks of them," : "");

  if (power && *power == 0)
    out += "The displays are turned off to save power. MPO is likely unavailable until they are on.\n";
  return out;
}
