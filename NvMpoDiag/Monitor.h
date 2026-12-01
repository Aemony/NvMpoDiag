// What Windows and the registry know about a monitor, beyond its mode.

#pragma once

#include "Report.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace monitor
{
  // Manufacturer and product as in an EDID, from a PnP id such as GSM84CD
  typedef std::array <uint8_t, 4> Id;

  inline std::optional <Id> ParseId (const std::wstring& pnp)
  {
    if (pnp.size () != 7) return std::nullopt;

    uint32_t mfg = 0, product = 0;
    for (size_t i = 0; i < 3; i++)
    {
      const wchar_t c = (pnp [i] >= L'a' && pnp [i] <= L'z') ? static_cast <wchar_t> (pnp [i] - 32) : pnp [i];
      if (c < L'A' || c > L'Z') return std::nullopt;
      mfg = (mfg << 5) | static_cast <uint32_t> (c - L'A' + 1);
    }
    for (size_t i = 3; i < 7; i++)
    {
      const wchar_t c = pnp [i];
      const int     d = (c >= L'0' && c <= L'9') ? c - L'0' : (c >= L'A' && c <= L'F') ? c - L'A' + 10 : (c >= L'a' && c <= L'f') ? c - L'a' + 10 : -1;
      if (d < 0) return std::nullopt;
      product = (product << 4) | static_cast <uint32_t> (d);
    }
    return Id { static_cast <uint8_t> (mfg >> 8), static_cast <uint8_t> (mfg), static_cast <uint8_t> (product), static_cast <uint8_t> (product >> 8) };
  }

  // Whether the driver patches the EDID of a monitor. The undocumented values start with its id.
  inline bool HasDriverOverride (HKEY hDriverKey, const Id& id)
  {
    constexpr wchar_t kPrefix [] = L"OverrideEdidFlags";
    for (DWORD i = 0; ; i++)
    {
      wchar_t              name [256] = { };
      DWORD                cch = ARRAYSIZE (name), type = 0;
      std::vector <BYTE>   data (4096);
      DWORD                cb  = static_cast <DWORD> (data.size ());
      const LSTATUS        st  = RegEnumValueW (hDriverKey, i, name, &cch, nullptr, &type, data.data (), &cb);

      if (st == ERROR_MORE_DATA) continue; // Neither of the sizes is expected
      if (st != ERROR_SUCCESS)   return false;
      if (type == REG_BINARY && cb >= id.size () && _wcsnicmp (name, kPrefix, ARRAYSIZE (kPrefix) - 1) == 0 && std::equal (id.begin (), id.end (), data.begin ())) return true;
    }
  }

  // Key of a monitor below HKLM, from its device path, which is like \\?\DISPLAY#GSM84CD#5&1&0&UID4352#{guid}
  inline std::wstring DeviceKey (const std::wstring& devicePath)
  {
    constexpr wchar_t kPrefix [] = L"\\\\?\\DISPLAY#";
    constexpr size_t  nPrefix    = ARRAYSIZE (kPrefix) - 1;
    if (_wcsnicmp (devicePath.c_str (), kPrefix, nPrefix) != 0) return L"";

    const size_t a = devicePath.find (L'#', nPrefix);
    const size_t b = (a == std::wstring::npos) ? a : devicePath.find (L'#', a + 1);
    if (b == std::wstring::npos || a == nPrefix || b == a + 1) return L"";

    const std::wstring id = devicePath.substr (nPrefix, a - nPrefix), instance = devicePath.substr (a + 1, b - a - 1);
    if (id.find (L'\\') != std::wstring::npos || instance.find (L'\\') != std::wstring::npos) return L"";
    return L"SYSTEM\\CurrentControlSet\\Enum\\DISPLAY\\" + id + L"\\" + instance + L"\\Device Parameters";
  }

  // Whether Windows replaces the EDID of a monitor
  inline bool HasWindowsOverride (const std::wstring& devicePath)
  {
    const std::wstring key = DeviceKey (devicePath);
    HKEY               h   = nullptr;
    if (key.empty () || RegOpenKeyExW (HKEY_LOCAL_MACHINE, (key + L"\\EDID_OVERRIDE").c_str (), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS) return false;

    DWORD values = 0;
    const bool ok = RegQueryInfoKeyW (h, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &values, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS && values > 0;
    RegCloseKey (h);
    return ok;
  }

  struct Mode
  {
    uint32_t width = 0, height = 0, refresh = 0;
    uint64_t Rate (void) const { return static_cast <uint64_t> (width) * height * refresh; }
  };

  struct Details
  {
    Mode fastest;                  // With the most pixels per second of those that Windows lists, 0 if unknown
    bool driverOverride  = false;
    bool windowsOverride = false;
  };

  inline Mode FastestMode (const std::wstring& gdi)
  {
    Mode best;
    for (DWORD i = 0; i < 100000; i++)
    {
      DEVMODEW m = { };
      m.dmSize = sizeof (m);
      if (! EnumDisplaySettingsW (gdi.c_str (), i, &m)) break;

      const Mode mode = { m.dmPelsWidth, m.dmPelsHeight, m.dmDisplayFrequency };
      if (mode.Rate () > best.Rate ()) best = mode;
    }
    return best;
  }

  // The report is null if there is none
  inline std::string Summary (const Details& d, const Mode& current, const Report* r)
  {
    std::string s;

    if (r && r->planes <= 1 && (r->reasons & kReasonGroup) && d.fastest.Rate () > 0)
    {
      Append (s, "  The fastest mode of this display is %u x %u @ %u Hz", d.fastest.width, d.fastest.height, d.fastest.refresh);
      s += (d.fastest.Rate () > current.Rate ()) ? ", which may need several outputs even while another mode is in use.\n" : ", which is in use.\n";
    }
    if (d.driverOverride)  s += "  The NVIDIA driver is set to change the EDID of this display (OverrideEdidFlags)\n";
    if (d.windowsOverride) s += "  Windows is set to replace the EDID of this display (EDID_OVERRIDE)\n";
    if (d.driverOverride || d.windowsOverride)
      s += "    Remove this before changing a setting on the display that adds or removes\n"
           "    modes, such as a display's OC mode.\n";
    return s;
  }
}
