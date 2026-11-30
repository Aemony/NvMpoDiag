// Graphics adapters as Windows' graphics kernel knows them.

#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace adapter
{
  typedef UINT Handle;

  struct QueryInfo {
    Handle hAdapter;
    UINT   Type;                  // 41 = KMTQAITYPE_PHYSICALADAPTERPNPKEY
    VOID*  pPrivateDriverData;
    UINT   PrivateDriverDataSize;
  };

  struct QueryPnpKey {
    UINT   PhysicalAdapterIndex;
    UINT   PnPKeyType;            // 2 = D3DKMT_PNP_KEY_SOFTWARE
    WCHAR* pDest;
    UINT*  pCchDest;
  };

  struct AdapterInfo { Handle hAdapter; LUID luid; ULONG sources; BOOL precise; };
  struct EnumInfo    { ULONG count; AdapterInfo* list; };
  struct CloseInfo   { Handle hAdapter; };

  template <typename T> T Gdi (const char* name)
  {
    HMODULE hGdi = LoadLibraryExW (L"gdi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return hGdi ? reinterpret_cast <T> (reinterpret_cast <void*> (GetProcAddress (hGdi, name))) : nullptr;
  }

  // Windows assigns a new id whenever an adapter is started, which includes restarts of its driver
  inline uint64_t Id (const LUID& luid)
  {
    return (static_cast <uint64_t> (static_cast <uint32_t> (luid.HighPart)) << 32) | luid.LowPart;
  }

  // Path of the driver key of an adapter below HKLM, empty if unknown
  inline std::wstring DriverKey (Handle hAdapter)
  {
    auto pQuery = Gdi <LONG (APIENTRY *)(const QueryInfo*)> ("D3DKMTQueryAdapterInfo");
    if (! pQuery) return L"";

    WCHAR       path [512] = { };
    UINT        cch        = ARRAYSIZE (path) - 1;
    QueryPnpKey key        = { 0, 2, path, &cch };
    QueryInfo   query      = { hAdapter, 41, &key, sizeof (key) };
    if (pQuery (&query) != 0) return L"";

    constexpr wchar_t kRoot [] = L"\\REGISTRY\\MACHINE\\";
    constexpr size_t  nRoot    = ARRAYSIZE (kRoot) - 1;
    return _wcsnicmp (path, kRoot, nRoot) == 0 ? std::wstring (path + nRoot) : L"";
  }

  // The last two parts of a driver key, {class}\index. The parts before them depend on how it was found.
  inline std::wstring Tail (const std::wstring& key)
  {
    const size_t a = key.rfind (L'\\');
    if (a == std::wstring::npos || a == 0) return L"";
    const size_t b = key.rfind (L'\\', a - 1);
    return b == std::wstring::npos ? key : key.substr (b + 1);
  }

  inline bool SameKey (const std::wstring& a, const std::wstring& b)
  {
    const std::wstring x = Tail (a), y = Tail (b);
    return ! x.empty () && _wcsicmp (x.c_str (), y.c_str ()) == 0;
  }

  // Id of the adapter with a driver key, 0 if unknown
  inline uint64_t IdFromDriverKey (const std::wstring& driverKey)
  {
    auto pEnum  = Gdi <LONG (APIENTRY *)(EnumInfo*)>        ("D3DKMTEnumAdapters2");
    auto pClose = Gdi <LONG (APIENTRY *)(const CloseInfo*)> ("D3DKMTCloseAdapter");
    if (! pEnum || ! pClose) return 0;

    std::vector <AdapterInfo> list (64);
    EnumInfo info = { static_cast <ULONG> (list.size ()), list.data () };
    if (pEnum (&info) != 0) return 0;

    uint64_t id = 0;
    for (ULONG i = 0; i < info.count && i < list.size (); i++)
    {
      if (id == 0 && SameKey (DriverKey (list [i].hAdapter), driverKey)) id = Id (list [i].luid);

      const CloseInfo close = { list [i].hAdapter };
      pClose (&close);
    }
    return id;
  }
}
