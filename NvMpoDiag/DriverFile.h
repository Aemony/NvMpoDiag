// Checks that the installed driver supports the diagnostics command, by reading its file.
//   Nothing is sent to the driver.
//
// nvlddmkm.sys has a table describing each private command it accepts. An entry is 0x38 bytes:
//
//   00  command            08  packet size (64-bit)    18  flags         28  validation function
//   04  0                  10  type                    1C  flags
//                          14  administrators only
//
// Type 3 requires the exact packet size. The validation function of the diagnostics command
//   compares the packet's version field, at offset 30, with the version it supports.

#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace driver
{
  struct Loaded { std::wstring path; uint32_t imageSize = 0; };

  // Path and size of the nvlddmkm.sys that is running, which may not be the newest one
  //   installed if Windows has not been restarted since an update.
  inline bool FindLoaded (Loaded& out)
  {
    struct Module  { HANDLE section; PVOID mapped, base; ULONG size, flags; USHORT order [3], nameOffset; CHAR path [256]; };
    struct Modules { ULONG count; Module list [1]; };
    typedef LONG (NTAPI *NtQuerySystemInformation_pfn)(ULONG, PVOID, ULONG, PULONG);

    auto pQuery = reinterpret_cast <NtQuerySystemInformation_pfn> (reinterpret_cast <void*> (
                    GetProcAddress (GetModuleHandleW (L"ntdll.dll"), "NtQuerySystemInformation")));
    if (! pQuery) return false;

    constexpr LONG kLengthMismatch = static_cast <LONG> (0xC0000004);
    std::vector <uint8_t> buf (1u << 18);
    LONG  st = kLengthMismatch;
    ULONG cb = 0;

    for (int i = 0; i < 5 && st == kLengthMismatch; i++)
    {
      st = pQuery (11 /* SystemModuleInformation */, buf.data (), static_cast <ULONG> (buf.size ()), &cb);
      if (st == kLengthMismatch) buf.resize (buf.size () * 2);
    }
    if (st != 0) return false;

    const auto* mods = reinterpret_cast <const Modules*> (buf.data ());
    int found = 0;

    for (ULONG i = 0; i < mods->count; i++)
    {
      const Module& m = mods->list [i];
      if (m.nameOffset >= sizeof (m.path) || _stricmp (m.path + m.nameOffset, "nvlddmkm.sys") != 0) continue;
      found++;

      wchar_t wide [512] = { };
      MultiByteToWideChar (CP_ACP, 0, m.path, -1, wide, ARRAYSIZE (wide) - 1);
      std::wstring path = wide;

      if (_wcsnicmp (path.c_str (), L"\\SystemRoot\\", 12) == 0)
      {
        wchar_t win [MAX_PATH] = { };
        GetSystemWindowsDirectoryW (win, MAX_PATH);
        path = std::wstring (win) + path.substr (11);
      }
      else if (_wcsnicmp (path.c_str (), L"\\??\\", 4) == 0) path = path.substr (4);

      out.path      = path;
      out.imageSize = m.size;
    }
    return found == 1;
  }

  // ---------------------------------------------------------------------------
  struct Expectation { uint32_t command, size, version; };

  class Image
  {
  public:
    bool Load (const std::wstring& path, std::string& why)
    {
      HANDLE h = CreateFileW (path.c_str (), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
      if (h == INVALID_HANDLE_VALUE) { why = "its file could not be opened"; return false; }

      LARGE_INTEGER size = { };
      bool ok = GetFileSizeEx (h, &size) && size.QuadPart > 0x1000 && size.QuadPart < (1ll << 30);
      if (ok)
      {
        m_data.resize (static_cast <size_t> (size.QuadPart));
        size_t done = 0;
        while (ok && done < m_data.size ())
        {
          DWORD got = 0;
          const DWORD want = static_cast <DWORD> (m_data.size () - done < (1u << 24) ? m_data.size () - done : (1u << 24));
          ok    = ReadFile (h, m_data.data () + done, want, &got, nullptr) && got > 0;
          done += got;
        }
      }
      CloseHandle (h);
      if (! ok) { why = "its file could not be read"; return false; }

      const auto* dos = At <IMAGE_DOS_HEADER> (0);
      if (! dos || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0) { why = "its file is not a valid image"; return false; }

      const auto* nt = At <IMAGE_NT_HEADERS64> (static_cast <size_t> (dos->e_lfanew));
      if (! nt || nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
                  nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) { why = "its file is not a 64-bit x86 image"; return false; }

      m_base      = nt->OptionalHeader.ImageBase;
      m_imageSize = nt->OptionalHeader.SizeOfImage;
      m_sections  = static_cast <size_t> (dos->e_lfanew) + FIELD_OFFSET (IMAGE_NT_HEADERS64, OptionalHeader) + nt->FileHeader.SizeOfOptionalHeader;
      m_count     = nt->FileHeader.NumberOfSections;
      return true;
    }

    uint32_t ImageSize (void) const { return m_imageSize; }

    // True if the file describes exactly one command as expected
    bool Supports (const Expectation& want, std::string& why) const
    {
      const uint32_t wanted [8] = { want.command, 0, want.size, 0, 3, 1, 0, 0 };
      size_t   entry = 0;
      unsigned hits  = 0;

      for (size_t off = 0; off + kEntry <= m_data.size (); )
      {
        const void* p = memchr (m_data.data () + off, static_cast <int> (want.command & 0xFF), m_data.size () - kEntry + 1 - off);
        if (! p) break;
        off = static_cast <size_t> (static_cast <const uint8_t*> (p) - m_data.data ());
        if (memcmp (p, wanted, sizeof (wanted)) == 0) { entry = off; hits++; }
        off++;
      }

      if (hits == 0) { why = "it does not have the command in the expected form"; return false; }
      if (hits  > 1) { why = "the command was found more than once";              return false; }

      // The neighbors must be commands of the same group, or the end of the table
      const uint32_t* prev = (entry >= kEntry) ? At <uint32_t> (entry - kEntry) : nullptr;
      const uint32_t* next = At <uint32_t> (entry + kEntry);
      const uint32_t  group = want.command >> 24;

      if (! prev || ! next || (*prev >> 24) != group || *prev >= want.command ||
                              (*next != 0xFFFFFFFF && ((*next >> 24) != group || *next <= want.command))) {
        why = "the command is not in a command table";
        return false;
      }

      // The validation function must compare the version field with the expected version
      const uint64_t* va   = At <uint64_t> (entry + 0x28);
      const size_t    code = (va && *va > m_base && *va - m_base < m_imageSize) ? FileOffset (static_cast <uint32_t> (*va - m_base)) : 0;

      if (code == 0 || code + kCode > m_data.size ()) { why = "the command has no validation function"; return false; }

      for (size_t i = code; i + 4 <= code + kCode; i++)
      {
        const uint8_t* b = m_data.data () + i;                       // cmp dword ptr [reg+30h], version
        if (b [0] == 0x83 && b [1] >= 0x78 && b [1] <= 0x7F && b [1] != 0x7C && b [2] == 0x30 && b [3] == want.version) return true;
      }
      why = "the command uses another diagnostics version";
      return false;
    }

  private:
    static constexpr size_t kEntry = 0x38;
    static constexpr size_t kCode  = 0x40; // How much of the validation function is searched

    template <typename T> const T* At (size_t off) const
    {
      return (off <= m_data.size () && sizeof (T) <= m_data.size () - off) ? reinterpret_cast <const T*> (m_data.data () + off) : nullptr;
    }

    size_t FileOffset (uint32_t rva) const
    {
      for (unsigned i = 0; i < m_count; i++)
      {
        const auto* s = At <IMAGE_SECTION_HEADER> (m_sections + i * sizeof (IMAGE_SECTION_HEADER));
        if (! s) return 0;
        // Only code may be referenced
        if ((s->Characteristics & IMAGE_SCN_MEM_EXECUTE) && rva >= s->VirtualAddress && rva - s->VirtualAddress < s->SizeOfRawData)
          return static_cast <size_t> (rva - s->VirtualAddress) + s->PointerToRawData;
      }
      return 0;
    }

    std::vector <uint8_t> m_data;
    uint64_t              m_base      = 0;
    uint32_t              m_imageSize = 0;
    size_t                m_sections  = 0;
    unsigned              m_count     = 0;
  };

  // Checks the driver that is running
  inline bool Check (const Expectation& want, std::string& why)
  {
    Loaded loaded;
    if (! FindLoaded (loaded)) { why = "the running driver could not be identified"; return false; }

    Image image;
    if (! image.Load (loaded.path, why)) return false;

    if (image.ImageSize () != loaded.imageSize) { why = "its file does not match the running driver, restart Windows"; return false; }

    return image.Supports (want, why);
  }
}
