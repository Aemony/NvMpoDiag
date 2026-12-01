// NvMpoConfig - Changes the registry values that control MPO in NVIDIA's display driver.

#include "../Common/Adapter.h"
#include "../Common/WindowsSettings.h"
#include "MpoRegistry.h"
#include "resource.h"
#include "Version.h"

#include <initguid.h>
#include <devguid.h>
#include <setupapi.h>
#include <commctrl.h>
#include <windowsx.h>
#include <cstdio>
#include <vector>

#pragma comment (lib, "advapi32.lib")
#pragma comment (lib, "comctl32.lib")
#pragma comment (lib, "setupapi.lib")
#pragma comment (lib, "user32.lib")

constexpr uint32_t kMaxPlanesListed = 8;
constexpr wchar_t  kTitle []        = L"NVIDIA MPO Configuration";

struct Gpu { std::wstring name, keyPath, instance; };

static std::vector <Gpu> g_gpus;
static mpo::Values       g_saved;         // What the registry holds for the selected GPU
static bool              g_usable = false; // Whether g_saved could be read
static mpo::Values       g_backup;         // From before the first change
static bool              g_hasBackup = false;
static bool              g_restarting = false;

// ---------------------------------------------------------------------------
// The driver key is resolved through the device, as its index can change when the
//   driver is reinstalled and old indexes can be left behind.
static std::vector <Gpu> FindGpus (void)
{
  std::vector <Gpu> out;

  HDEVINFO hSet = SetupDiGetClassDevsW (&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, DIGCF_PRESENT);
  if (hSet == INVALID_HANDLE_VALUE) return out;

  SP_DEVINFO_DATA dev = { };
  dev.cbSize = sizeof (dev);

  for (DWORD i = 0; SetupDiEnumDeviceInfo (hSet, i, &dev); i++)
  {
    wchar_t hwid [1024] = { }, desc [256] = { }, driver [256] = { };

    auto Get = [&](DWORD prop, wchar_t* buf, size_t cch)
    {
      // Room for the double terminator of multi-string properties is left at the end
      return SetupDiGetDeviceRegistryPropertyW (hSet, &dev, prop, nullptr, reinterpret_cast <BYTE*> (buf),
                                                static_cast <DWORD> ((cch - 2) * sizeof (wchar_t)), nullptr) != FALSE;
    };

    if (! Get (SPDRP_HARDWAREID, hwid, ARRAYSIZE (hwid)) || ! wcsstr (hwid, L"VEN_10DE")) continue;
    if (! Get (SPDRP_DRIVER,   driver, ARRAYSIZE (driver)))                                continue;
    if (! Get (SPDRP_DEVICEDESC, desc, ARRAYSIZE (desc))) wcscpy_s (desc, L"NVIDIA GPU");

    wchar_t instance [512] = { };
    SetupDiGetDeviceInstanceIdW (hSet, &dev, instance, ARRAYSIZE (instance), nullptr);

    out.push_back ({ desc, std::wstring (L"SYSTEM\\CurrentControlSet\\Control\\Class\\") + driver, instance });
  }

  SetupDiDestroyDeviceInfoList (hSet);
  return out;
}

// Restarts a device, which has its driver read the values again
static DWORD RestartDevice (const std::wstring& instance, bool& needsReboot)
{
  needsReboot = false;

  HDEVINFO hSet = SetupDiCreateDeviceInfoList (nullptr, nullptr);
  if (hSet == INVALID_HANDLE_VALUE) return GetLastError ();

  SP_DEVINFO_DATA dev = { };
  dev.cbSize = sizeof (dev);

  SP_PROPCHANGE_PARAMS change = { };
  change.ClassInstallHeader.cbSize          = sizeof (change.ClassInstallHeader);
  change.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
  change.StateChange                        = DICS_PROPCHANGE;
  change.Scope                              = DICS_FLAG_CONFIGSPECIFIC;

  DWORD err = ERROR_SUCCESS;
  if (! SetupDiOpenDeviceInfoW (hSet, instance.c_str (), nullptr, 0, &dev) ||
      ! SetupDiSetClassInstallParamsW (hSet, &dev, &change.ClassInstallHeader, sizeof (change)) ||
      ! SetupDiCallClassInstaller (DIF_PROPERTYCHANGE, hSet, &dev))
    err = GetLastError ();
  else
  {
    SP_DEVINSTALL_PARAMS_W params = { };
    params.cbSize = sizeof (params);
    needsReboot   = SetupDiGetDeviceInstallParamsW (hSet, &dev, &params) && (params.Flags & (DI_NEEDRESTART | DI_NEEDREBOOT)) != 0;
  }

  SetupDiDestroyDeviceInfoList (hSet);
  return err;
}

static std::wstring ErrorText (LSTATUS st)
{
  wchar_t buf [512] = { };
  FormatMessageW (FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, st, 0, buf, ARRAYSIZE (buf), nullptr);
  return buf;
}

static const Gpu* SelectedGpu (HWND hDlg)
{
  const int i = ComboBox_GetCurSel (GetDlgItem (hDlg, IDC_GPU));
  return (i >= 0 && static_cast <size_t> (i) < g_gpus.size ()) ? &g_gpus [i] : nullptr;
}



// ---------------------------------------------------------------------------
static const int kModeIds [] = { IDC_MODE_DEFAULT, IDC_MODE_OFF, IDC_MODE_SPLIT, IDC_MODE_CUSTOM };
static const int kBitIds  [] = { IDC_BIT0, IDC_BIT1, IDC_BIT2, IDC_BIT3 };

// The values that Apply would write
static mpo::Values FromControls (HWND hDlg)
{
  mpo::Values v = g_saved;

  for (uint32_t i = 0; i < ARRAYSIZE (kModeIds); i++)
  {
    if (IsDlgButtonChecked (hDlg, kModeIds [i]) != BST_CHECKED) continue;
    if (i == g_saved.control.value_or (mpo::Control_Default)) v.control = g_saved.control; // Unchanged
    else if (i == mpo::Control_Default) v.control.reset ();
    else                                v.control = i;
  }

  // The bits only matter in custom mode and are otherwise left as they are
  if (v.control == std::optional <uint32_t> (mpo::Control_Custom))
  {
    uint32_t bits = g_saved.userControl.value_or (0) & ~static_cast <uint32_t> (mpo::Bits_Known);
    for (uint32_t i = 0; i < ARRAYSIZE (kBitIds); i++)
      if (IsDlgButtonChecked (hDlg, kBitIds [i]) == BST_CHECKED) bits |= (1u << i);
    v.userControl = bits;
  }

  HWND      hPlanes = GetDlgItem (hDlg, IDC_PLANES);
  const int sel     = ComboBox_GetCurSel (hPlanes);
  if (sel >= 0)
  {
    const uint32_t n = static_cast <uint32_t> (ComboBox_GetItemData (hPlanes, sel));
    if (n == 0) v.maxPlanes.reset ();
    else        v.maxPlanes = n;
  }
  return v;
}

static std::wstring Hex (const std::optional <uint32_t>& v)
{
  if (! v) return L"not set";
  wchar_t buf [16];
  swprintf_s (buf, L"0x%X", *v);
  return buf;
}

static void Refresh (HWND hDlg)
{
  const mpo::Values v       = FromControls (hDlg);
  const bool        custom  = (IsDlgButtonChecked (hDlg, IDC_MODE_CUSTOM) == BST_CHECKED);
  const bool        changed = (v != g_saved);

  // Bits that the driver would ignore are disabled, but keep their state
  auto Checked = [&](int id) { return IsDlgButtonChecked (hDlg, id) == BST_CHECKED; };

  const bool bit0 = g_usable && custom;
  const bool bit1 = bit0 && Checked (IDC_BIT0);
  const bool bit2 = bit1 && ! Checked (IDC_BIT1);
  const bool bit3 = bit2 && Checked (IDC_BIT2);

  EnableWindow (GetDlgItem (hDlg, IDC_BIT0), bit0);
  EnableWindow (GetDlgItem (hDlg, IDC_BIT1), bit1);
  EnableWindow (GetDlgItem (hDlg, IDC_BIT2), bit2);
  EnableWindow (GetDlgItem (hDlg, IDC_BIT3), bit3);

  for (int id : { IDC_PRESET_SPLIT, IDC_PRESET_SHARE, IDC_PRESET_FULL }) EnableWindow (GetDlgItem (hDlg, id), g_usable);

  EnableWindow (GetDlgItem (hDlg, IDC_APPLY), g_usable && changed);
  EnableWindow (GetDlgItem (hDlg, IDC_RESET), g_usable && g_saved != mpo::Values { });
  EnableWindow (GetDlgItem (hDlg, IDC_RESTORE), g_usable && g_hasBackup && g_saved != g_backup);
  EnableWindow (GetDlgItem (hDlg, IDC_RESTART), ! g_restarting && SelectedGpu (hDlg) && ! SelectedGpu (hDlg)->instance.empty ());

  if (! g_usable) return;

  SetDlgItemTextW (hDlg, IDC_EFFECT, (L"Result: " + mpo::Describe (v)).c_str ());
  SetDlgItemTextW (hDlg, IDC_RAW,    (L"MpoControl " + Hex (v.control) + L",  MpoUserControl " + Hex (v.userControl) +
                                      L",  MaxExposedPlanesPerSource " + Hex (v.maxPlanes)).c_str ());
}

static void ToControls (HWND hDlg)
{
  const uint32_t control = g_saved.control.value_or (mpo::Control_Default);
  for (uint32_t i = 0; i < ARRAYSIZE (kModeIds); i++)
    CheckDlgButton (hDlg, kModeIds [i], g_usable && control == i ? BST_CHECKED : BST_UNCHECKED);

  // Dynamic sharing with early reclaim is suggested if the bits have never been set
  const uint32_t bits = g_saved.userControl.value_or (mpo::Bit_Enable | mpo::Bit_Share | mpo::Bit_Reclaim);
  for (uint32_t i = 0; i < ARRAYSIZE (kBitIds); i++)
    CheckDlgButton (hDlg, kBitIds [i], (bits & (1u << i)) ? BST_CHECKED : BST_UNCHECKED);

  HWND hPlanes = GetDlgItem (hDlg, IDC_PLANES);
  ComboBox_ResetContent (hPlanes);

  auto Add = [&](const std::wstring& text, uint32_t n)
  {
    const int i = ComboBox_AddString (hPlanes, text.c_str ());
    ComboBox_SetItemData (hPlanes, i, n);
    if (g_saved.maxPlanes.value_or (0) == n) ComboBox_SetCurSel (hPlanes, i);
  };

  Add (L"Driver default (3 with several displays)", 0);
  for (uint32_t n = 1; n <= kMaxPlanesListed; n++) Add (std::to_wstring (n), n);
  if (g_saved.maxPlanes.value_or (0) > kMaxPlanesListed)
    Add (std::to_wstring (*g_saved.maxPlanes), *g_saved.maxPlanes);

  Refresh (hDlg);
}

// MPO can be turned off in Windows as well, whatever the driver offers
static void ShowWindowsSettings (HWND hDlg)
{
  const WindowsSettings s = ReadWindowsSettings ();

  std::wstring text;
  if (s.KernelOff ()) text = L"DisableOverlays";
  if (s.DwmOff    ()) text += (text.empty () ? L"" : L" and ") + std::wstring (L"OverlayTestMode");
  if (! text.empty ()) text = L"MPO is also turned off in Windows, by " + text + L".";
  SetDlgItemTextW (hDlg, IDC_WINDOWS, text.c_str ());
}

// Whether the values are in effect, which changes without us when the driver is restarted
static void ShowPending (HWND hDlg)
{
  const Gpu* gpu = SelectedGpu (hDlg);
  if (! gpu || ! g_usable) return;

  const bool pending = mpo::IsRestartPending (HKEY_LOCAL_MACHINE, mpo::BaselinePath (gpu->keyPath),
                                              adapter::IdFromDriverKey (gpu->keyPath), g_saved);
  SetDlgItemTextW (hDlg, IDC_STATUS, pending ? L"Restart Windows or the display driver to apply these values." : L"");
}

static void LoadSelected (HWND hDlg)
{
  g_saved     = { };
  g_backup    = { };
  g_usable    = false;
  g_hasBackup = false;

  if (const Gpu* gpu = SelectedGpu (hDlg))
  {
    g_hasBackup = ! gpu->instance.empty () && mpo::ReadBackup (HKEY_LOCAL_MACHINE, mpo::BackupPath (gpu->instance), g_backup);

    HKEY    hKey = nullptr;
    LSTATUS st   = RegOpenKeyExW (HKEY_LOCAL_MACHINE, gpu->keyPath.c_str (), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &hKey);
    if (st == ERROR_SUCCESS) {
      st = mpo::Read (hKey, g_saved);
      RegCloseKey (hKey);
    }
    g_usable = (st == ERROR_SUCCESS);
    if (! g_usable)
      SetDlgItemTextW (hDlg, IDC_STATUS, (L"Could not read the values: " + ErrorText (st)).c_str ());
    else
      ShowPending (hDlg);
  }
  else SetDlgItemTextW (hDlg, IDC_STATUS, L"No NVIDIA graphics card was found.");

  ToControls (hDlg);
}

static bool Save (HWND hDlg, const mpo::Values& values, bool restore = false)
{
  const Gpu* gpu = SelectedGpu (hDlg);
  if (! gpu || ! g_usable) return false;

  HKEY    hKey = nullptr;
  LSTATUS st   = RegOpenKeyExW (HKEY_LOCAL_MACHINE, gpu->keyPath.c_str (), 0, KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, &hKey);
  if (st == ERROR_SUCCESS)
  {
    // Not being able to keep the old values only costs the restart hint and the way back to them
    mpo::Values before;
    if (mpo::Read (hKey, before) == ERROR_SUCCESS)
    {
      mpo::KeepBaseline (HKEY_LOCAL_MACHINE, mpo::BaselinePath (gpu->keyPath), before, adapter::IdFromDriverKey (gpu->keyPath));
      if (! restore && ! gpu->instance.empty ()) mpo::KeepBackup (HKEY_LOCAL_MACHINE, mpo::BackupPath (gpu->instance), before);
    }

    st = mpo::Write (hKey, values);
    RegCloseKey (hKey);
  }

  if (st != ERROR_SUCCESS) {
    MessageBoxW (hDlg, (L"The values could not be saved.\n\n" + ErrorText (st)).c_str (), kTitle, MB_ICONERROR);
    return false;
  }

  // The next change starts from here
  if (restore) mpo::DeleteBackup (HKEY_LOCAL_MACHINE, mpo::BackupPath (gpu->instance));

  LoadSelected (hDlg);
  return true;
}

// Fills in the controls, nothing is saved until Apply
static void Preset (HWND hDlg, uint32_t mode, uint32_t bits)
{
  for (uint32_t i = 0; i < ARRAYSIZE (kModeIds); i++)
    CheckDlgButton (hDlg, kModeIds [i], mode == i ? BST_CHECKED : BST_UNCHECKED);

  if (mode == mpo::Control_Custom)
    for (uint32_t i = 0; i < ARRAYSIZE (kBitIds); i++)
      CheckDlgButton (hDlg, kBitIds [i], (bits & (1u << i)) ? BST_CHECKED : BST_UNCHECKED);

  Refresh (hDlg);
}

static void RemoveAll (HWND hDlg)
{
  if (MessageBoxW (hDlg, L"This removes MpoControl, MpoUserControl and MaxExposedPlanesPerSource, and returns to the driver's defaults "
                         L"once Windows or the display driver has been restarted.\n\nRemove all values?", kTitle,
                         MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) == IDYES)
    Save (hDlg, mpo::Values { });
}

static void Restore (HWND hDlg)
{
  const std::wstring text = L"This restores the values from before they were first changed with this application:\n\n"
                            L"MpoControl: " + Hex (g_backup.control) + L"\nMpoUserControl: " + Hex (g_backup.userControl) +
                            L"\nMaxExposedPlanesPerSource: " + Hex (g_backup.maxPlanes) + L"\n\nRestore them?";
  if (g_hasBackup && MessageBoxW (hDlg, text.c_str (), kTitle, MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) == IDYES)
    Save (hDlg, mpo::Values (g_backup), true);
}

static void RestartDriver (HWND hDlg)
{
  const Gpu* gpu = SelectedGpu (hDlg);
  if (! gpu || gpu->instance.empty () || g_restarting) return;

  std::wstring text = L"This restarts the display driver of the " + gpu->name + L".\n\n"
                      L"The screens turn black for some seconds. Games and other applications that use the graphics card may close or "
                      L"crash, so save your work first.";
  if (g_usable && FromControls (hDlg) != g_saved) text += L"\n\nYour changes have not been applied yet, and will not take effect.";

  if (MessageBoxW (hDlg, (text + L"\n\nRestart the driver now?").c_str (), kTitle, MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) return;

  g_restarting = true;
  EnableWindow (GetDlgItem (hDlg, IDC_RESTART), FALSE);
  SetCursor (LoadCursorW (nullptr, IDC_WAIT));

  bool        needsReboot = false;
  const DWORD err         = RestartDevice (gpu->instance, needsReboot);

  g_restarting = false;
  SetCursor (LoadCursorW (nullptr, IDC_ARROW));

  // Unsaved changes in the controls are kept
  ShowPending (hDlg);
  Refresh     (hDlg);

  if (err != ERROR_SUCCESS)
    MessageBoxW (hDlg, (L"The driver could not be restarted. Restart Windows instead.\n\n" + ErrorText (static_cast <LSTATUS> (err))).c_str (), kTitle, MB_ICONERROR);
  else if (needsReboot)
    MessageBoxW (hDlg, L"The driver could not be restarted while it is in use. Restart Windows instead.", kTitle, MB_ICONWARNING);
}

// ---------------------------------------------------------------------------
static INT_PTR CALLBACK DlgProc (HWND hDlg, UINT msg, WPARAM wParam, LPARAM)
{
  switch (msg)
  {
    case WM_INITDIALOG:
    {
      SetWindowTextW (hDlg, (std::wstring (kTitle) + L" " + _CRT_WIDE (NVMPO_VERSION_STRING)).c_str ());

      g_gpus    = FindGpus ();
      HWND hGpu = GetDlgItem (hDlg, IDC_GPU);

      for (const auto& gpu : g_gpus)
      {
        const size_t slash = gpu.keyPath.rfind (L'\\');
        ComboBox_AddString (hGpu, (gpu.name + L" (" + gpu.keyPath.substr (slash + 1) + L")").c_str ());
      }
      if (! g_gpus.empty ()) ComboBox_SetCurSel (hGpu, 0);

      LoadSelected        (hDlg);
      ShowWindowsSettings (hDlg);
      return TRUE;
    }

    case WM_ACTIVATE:
      if (LOWORD (wParam) != WA_INACTIVE) { ShowPending (hDlg); ShowWindowsSettings (hDlg); }
      break;

    case WM_COMMAND:
      switch (LOWORD (wParam))
      {
        case IDC_GPU:
          if (HIWORD (wParam) == CBN_SELCHANGE) LoadSelected (hDlg);
          return TRUE;

        case IDC_PLANES:
          if (HIWORD (wParam) == CBN_SELCHANGE) Refresh (hDlg);
          return TRUE;

        case IDC_MODE_DEFAULT: case IDC_MODE_OFF: case IDC_MODE_SPLIT: case IDC_MODE_CUSTOM:
        case IDC_BIT0: case IDC_BIT1: case IDC_BIT2: case IDC_BIT3:
          if (HIWORD (wParam) == BN_CLICKED) Refresh (hDlg);
          return TRUE;

        case IDC_APPLY: Save (hDlg, FromControls (hDlg)); return TRUE;
        case IDC_RESET: RemoveAll (hDlg);                 return TRUE;
        case IDC_RESTORE: Restore       (hDlg);           return TRUE;
        case IDC_RESTART: RestartDriver (hDlg);           return TRUE;
        case IDCANCEL:  EndDialog (hDlg, 0);              return TRUE;

        case IDC_PRESET_SPLIT:
          Preset (hDlg, mpo::Control_FixedSplit, 0);
          return TRUE;
        case IDC_PRESET_SHARE:
          Preset (hDlg, mpo::Control_Custom, mpo::Bit_Enable | mpo::Bit_Share);
          return TRUE;
        case IDC_PRESET_FULL:
          Preset (hDlg, mpo::Control_Custom, mpo::Bit_Enable | mpo::Bit_Share | mpo::Bit_Reclaim);
          return TRUE;
      }
      break;
  }
  return FALSE;
}

int WINAPI wWinMain (_In_ HINSTANCE hInst, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int)
{
  INITCOMMONCONTROLSEX icc = { sizeof (icc), ICC_STANDARD_CLASSES };
  InitCommonControlsEx (&icc);
  return DialogBoxParamW (hInst, MAKEINTRESOURCEW (IDD_MAIN), nullptr, DlgProc, 0) == -1 ? 1 : 0;
}
