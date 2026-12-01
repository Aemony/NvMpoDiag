// Reading and writing of NVIDIA's MPO registry values.
//
// The values and their meanings come from static analysis of nvlddmkm.sys 621.35.

#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <optional>
#include <string>

namespace mpo
{
  constexpr wchar_t kControl     [] = L"MpoControl";
  constexpr wchar_t kUserControl [] = L"MpoUserControl";
  constexpr wchar_t kMaxPlanes   [] = L"MaxExposedPlanesPerSource";

  enum Control : uint32_t
  {
    Control_Default    = 0,
    Control_Off        = 1,
    Control_FixedSplit = 2,
    Control_Custom     = 3, // Uses MpoUserControl
  };

  enum UserBits : uint32_t
  {
    Bit_Enable  = 0x1,
    Bit_Split   = 0x2, // The driver ignores the two below when this is set
    Bit_Share   = 0x4,
    Bit_Reclaim = 0x8, // Only read when Bit_Share is
    Bits_Known  = 0xF,
  };

  // An empty optional means that the value does not exist
  struct Values
  {
    std::optional <uint32_t> control, userControl, maxPlanes;

    bool operator== (const Values& o) const
    { return control == o.control && userControl == o.userControl && maxPlanes == o.maxPlanes; }
    bool operator!= (const Values& o) const { return ! (*this == o); }
  };

  inline LSTATUS ReadDword (HKEY hKey, const wchar_t* name, std::optional <uint32_t>& out)
  {
    DWORD data = 0, cb = sizeof (data);
    const LSTATUS st = RegGetValueW (hKey, nullptr, name, RRF_RT_REG_DWORD, nullptr, &data, &cb);

    out.reset ();
    if (st == ERROR_SUCCESS) out = data;
    return (st == ERROR_FILE_NOT_FOUND) ? ERROR_SUCCESS : st;
  }

  inline LSTATUS WriteDword (HKEY hKey, const wchar_t* name, const std::optional <uint32_t>& value)
  {
    if (value) {
      const DWORD data = *value;
      return RegSetValueExW (hKey, name, 0, REG_DWORD, reinterpret_cast <const BYTE*> (&data), sizeof (data));
    }
    const LSTATUS st = RegDeleteValueW (hKey, name);
    return (st == ERROR_FILE_NOT_FOUND) ? ERROR_SUCCESS : st;
  }

  inline LSTATUS Read (HKEY hKey, Values& out)
  {
    LSTATUS                  st = ReadDword (hKey, kControl,     out.control);
    if (st == ERROR_SUCCESS) st = ReadDword (hKey, kUserControl, out.userControl);
    if (st == ERROR_SUCCESS) st = ReadDword (hKey, kMaxPlanes,   out.maxPlanes);
    return st;
  }

  // Restores the previous values if any of the writes fails
  inline LSTATUS Write (HKEY hKey, const Values& values)
  {
    Values  before;
    LSTATUS st = Read (hKey, before);
    if (st != ERROR_SUCCESS) return st;

                             st = WriteDword (hKey, kUserControl, values.userControl);
    if (st == ERROR_SUCCESS) st = WriteDword (hKey, kMaxPlanes,   values.maxPlanes);
    if (st == ERROR_SUCCESS) st = WriteDword (hKey, kControl,     values.control);

    if (st != ERROR_SUCCESS) {
      WriteDword (hKey, kControl,     before.control);
      WriteDword (hKey, kUserControl, before.userControl);
      WriteDword (hKey, kMaxPlanes,   before.maxPlanes);
    }
    return st;
  }

  // Volatile key with the values that the driver started with, see KeepBaseline
  inline std::wstring BaselinePath (const std::wstring& driverKey)
  {
    return L"SOFTWARE\\NvMpoConfig\\SinceBoot\\" + driverKey.substr (driverKey.rfind (L'\\') + 1);
  }

  constexpr wchar_t kAdapterId [] = L"AdapterId";

  // True if the values in a volatile key are from before changes that were made while the adapter had this id
  inline bool IsBaselineOf (HKEY hKey, uint64_t adapterId)
  {
    uint64_t stored = 0;
    DWORD    cb     = sizeof (stored);
    return adapterId != 0 &&
           RegGetValueW (hKey, nullptr, kAdapterId, RRF_RT_REG_QWORD, nullptr, &stored, &cb) == ERROR_SUCCESS && stored == adapterId;
  }

  // The values from before the first change since the driver started are kept in a volatile key,
  //   which Windows discards on restart. That tells whether the driver, which only reads the values
  //   when it starts, is running with what is stored now. The id of the adapter is kept as well, as
  //   a new one means that the driver was restarted, and read the values that were stored by then.
  inline LSTATUS KeepBaseline (HKEY hRoot, const std::wstring& path, const Values& values, uint64_t adapterId)
  {
    if (adapterId == 0) return ERROR_NOT_FOUND;

    HKEY    hKey = nullptr;
    LSTATUS st   = RegCreateKeyExW (hRoot, path.c_str (), 0, nullptr, REG_OPTION_VOLATILE, KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY,
                                    nullptr, &hKey, nullptr);
    if (st != ERROR_SUCCESS) return st;

    if (! IsBaselineOf (hKey, adapterId))
    {
      // The id comes last, so that it never belongs to other values
      st = RegDeleteValueW (hKey, kAdapterId);
      if (st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND) st = Write (hKey, values);
      if (st == ERROR_SUCCESS)
        st = RegSetValueExW (hKey, kAdapterId, 0, REG_QWORD, reinterpret_cast <const BYTE*> (&adapterId), sizeof (adapterId));
    }
    RegCloseKey (hKey);
    return st;
  }

  // False if nothing was changed since the driver started, or if that is not known
  inline bool ReadBaseline (HKEY hRoot, const std::wstring& path, uint64_t adapterId, Values& out)
  {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW (hRoot, path.c_str (), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &hKey) != ERROR_SUCCESS) return false;

    const bool ok = IsBaselineOf (hKey, adapterId) && Read (hKey, out) == ERROR_SUCCESS;
    RegCloseKey (hKey);
    return ok;
  }

  inline bool IsRestartPending (HKEY hRoot, const std::wstring& path, uint64_t adapterId, const Values& current)
  {
    Values baseline;
    return ReadBaseline (hRoot, path, adapterId, baseline) && baseline != current;
  }

  // Key with the values from before the first change. It is not below the volatile key, which cannot have such children.
  //   Keyed by the device, as the index of its driver key can change.
  inline std::wstring BackupPath (const std::wstring& deviceInstance)
  {
    std::wstring name = deviceInstance;
    for (auto& c : name) if (c == L'\\') c = L'#';
    return L"SOFTWARE\\NvMpoConfig.Backup\\" + name;
  }

  constexpr wchar_t kComplete [] = L"Complete";

  inline bool ReadBackup (HKEY hRoot, const std::wstring& path, Values& out)
  {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW (hRoot, path.c_str (), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &hKey) != ERROR_SUCCESS) return false;

    std::optional <uint32_t> complete;
    const bool ok = ReadDword (hKey, kComplete, complete) == ERROR_SUCCESS && complete.value_or (0) == 1 && Read (hKey, out) == ERROR_SUCCESS;
    RegCloseKey (hKey);
    return ok;
  }

  // Does nothing if there is a backup already
  inline LSTATUS KeepBackup (HKEY hRoot, const std::wstring& path, const Values& values)
  {
    Values existing;
    if (ReadBackup (hRoot, path, existing)) return ERROR_SUCCESS;

    HKEY    hKey = nullptr;
    LSTATUS st   = RegCreateKeyExW (hRoot, path.c_str (), 0, nullptr, 0, KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &hKey, nullptr);
    if (st != ERROR_SUCCESS) return st;

    st = WriteDword (hKey, kComplete, std::nullopt);
    if (st == ERROR_SUCCESS) st = Write (hKey, values);
    if (st == ERROR_SUCCESS) st = WriteDword (hKey, kComplete, 1); // Comes last, so that a backup is never in part
    RegCloseKey (hKey);
    return st;
  }

  inline LSTATUS DeleteBackup (HKEY hRoot, const std::wstring& path)
  {
    const LSTATUS st = RegDeleteKeyExW (hRoot, path.c_str (), KEY_WOW64_64KEY, 0);
    return (st == ERROR_FILE_NOT_FOUND) ? ERROR_SUCCESS : st;
  }

  // What the driver makes of a combination of values
  inline std::wstring Describe (const Values& v)
  {
    switch (v.control.value_or (Control_Default))
    {
      case Control_Default:    return L"Driver default. MPO is on. Only some newer cards offer it on several displays at once, depending on the driver.";
      case Control_Off:        return L"MPO is off in the driver.";
      case Control_FixedSplit: return L"MPO is on for several displays. Each display gets its own planes.";
      case Control_Custom:     break;
      default:                 return L"Unknown MpoControl value.";
    }

    const uint32_t bits = v.userControl.value_or (0);

    if (! (bits & Bit_Enable)) return (bits & Bits_Known) ? L"MPO is off. Without bit 0 the driver ignores the other bits." : L"MPO is off.";
    if (bits & Bit_Split)      return (bits & (Bit_Share | Bit_Reclaim))
                                    ? L"MPO is on for several displays with a fixed split. Bit 1 makes the driver ignore bits 2 and 3."
                                    : L"MPO is on for several displays. Each display gets its own planes.";
    if (bits & Bit_Share)      return (bits & Bit_Reclaim)
                                    ? L"MPO is on for several displays. Displays can borrow planes from each other, and idle planes are reclaimed early."
                                    : L"MPO is on for several displays. Displays can borrow planes from each other.";
    return (bits & Bit_Reclaim) ? L"MPO is on for one display at a time. Bit 3 has no effect without bit 2."
                                : L"MPO is on for one display at a time.";
  }
}
