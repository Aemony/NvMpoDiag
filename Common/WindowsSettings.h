// Settings of Windows that affect MPO.

#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <optional>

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
