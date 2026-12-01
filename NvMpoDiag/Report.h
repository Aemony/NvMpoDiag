// The diagnostics packet of NVIDIA's display driver, and what can be read from its answers.
//
// Derived from nvlddmkm.sys 621.35.

#pragma once

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// The escape packet
// ---------------------------------------------------------------------------
constexpr uint32_t NV_ESC_MAGIC       = 0x4E564441; // NVDA
constexpr uint32_t NV_ESC_VERSION     = 0x00010002; // Kernel checks the high word (1)
constexpr uint32_t NV_ESC_TAG_ANY     = 0x4E562A2A; // NV**
constexpr uint32_t NV_ESC_MPO_DIAG    = 0x06000013;
constexpr uint32_t NV_MPO_DIAG_SIZE   = 0xAAAF;     // Kernel requires this exact size
constexpr uint32_t NV_MPO_DIAG_VER    = 5;          // Kernel requires this exact version
constexpr uint32_t NV_VERIFIED_DRIVER = 62135;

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

typedef std::vector <uint8_t> Buffer;

inline Buffer MakeRequest (uint32_t target)
{
  NV_MPO_DIAG_REQUEST req = { };
  req.magic       = NV_ESC_MAGIC;
  req.version     = NV_ESC_VERSION;
  req.size        = NV_MPO_DIAG_SIZE;
  req.tag         = NV_ESC_TAG_ANY;
  req.command     = NV_ESC_MPO_DIAG;
  req.diagVersion = NV_MPO_DIAG_VER;
  req.idType      = 1;
  req.displayId   = target;

  Buffer buf (NV_MPO_DIAG_SIZE, 0);
  memcpy (buf.data (), &req, sizeof (req));
  return buf;
}

template <typename T> T At (const Buffer& b, size_t off)
{
  T v { };
  if (off <= b.size () && sizeof (T) <= b.size () - off) memcpy (&v, b.data () + off, sizeof (T));
  return v;
}

inline int32_t Status (const Buffer& b) { return At <int32_t> (b, 0x2C); }

// ---------------------------------------------------------------------------
struct Reason { uint32_t bit, code; const char* text; };

// Seen when a display advertises modes that need several outputs of the GPU, even while
//   the mode in use only needs one. Limiting what the display advertises resolved it.
constexpr uint32_t kReasonGroup = 0x080;

// The text is an interpretation of the code setting each bit, not NVIDIA's names.
static const Reason kReasons [] = {
  { 0x001,        0x00, "Driver-internal request" },
  { 0x002,        0x01, "Driver-internal request" },
  { 0x004,        0x02, "Driver-internal request" },
  { 0x008,        0x03, "Driver-internal request" },
  { 0x020,        0x04, "Two special display lists are both in use, purpose unknown" },
  { 0x040,        0x10, "Output mode check: color format, bit depth or timing" },
  { kReasonGroup, 0x11, "The GPU treats the display as a group of outputs" },
  { 0x100,        0x12, "Unidentified" },
  { 0x200,        0x13, "Desktop or output color depth above the allowed limit" },
  { 0x400,        0x14, "Hardware-specific restriction" },
  { 0x800,        0x15, "Special monitor type on an older WDDM version" },
};

// Validation results seen in the driver's escape front-end
inline const char* StatusText (int32_t s)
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
struct Plane
{
  uint32_t    slot;
  int32_t     v [13]; // Id, then three rectangles as left/top/right/bottom: source, destination and presumably clip
  bool        empty;  // Part of the flip, but with nothing to show
  std::string owner;  // Process that it shows, which only NvMpoMon looks up. Empty if unknown.
};

struct Report
{
  uint32_t            source = 0, hwPlanes = 0, planes = 0, reasons = 0, flipPlanes = 0, outputs = 0;
  std::vector <Plane> flip;
  uint32_t            visible = 0;        // Planes of the last flip that have content
  bool                hasMpo = false;     // The display was given MPO
  bool                extraKnown = false;
  uint32_t            extra = 0;          // Planes beyond the first of each display, summed over all displays of the GPU
};

inline Report Parse (const Buffer& b)
{
  Report r;
  r.source     = At <uint32_t> (b, 0x3C);
  r.hwPlanes   = At <uint32_t> (b, 0x40);
  r.planes     = At <uint32_t> (b, 0x44);
  r.reasons    = At <uint32_t> (b, 0x4E);
  r.outputs    = At <uint32_t> (b, 0x616);
  r.flipPlanes = At <uint32_t> (b, 0xA74B);
  r.hasMpo     = At <uint8_t>  (b, 0x4D) != 0;
  r.extraKnown = At <uint8_t>  (b, 0x4C) != 0;
  r.extra      = r.extraKnown ? At <uint32_t> (b, 0x48) : 0;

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
    r.flip.push_back (p);
    if (! p.empty) r.visible++;
  }
  return r;
}

// What Windows knows about the display that was asked about
struct Expected { uint32_t source, target; };

// Returns why an answer cannot be trusted, or null if nothing looks wrong
inline const char* Distrust (const Buffer& b, const Report& r, const Expected* win)
{
  constexpr uint32_t kKnownReasons = 0xFEF;

  if (At <uint32_t> (b, 0x00) != NV_ESC_MAGIC    || At <uint32_t> (b, 0x10) != NV_ESC_MPO_DIAG ||
      At <uint32_t> (b, 0x30) != NV_MPO_DIAG_VER || At <uint32_t> (b, 0x34) != 1)  return "the header was changed";

  const uint32_t target = At <uint32_t> (b, 0x38);

  if (win && target   != win->target)               return "it is for another display";
  if (win && r.source != win->source)               return "its source is not the one that Windows uses";
  if (r.source     >= 16)                           return "its source is out of range";
  if (r.hwPlanes   ==  0 || r.hwPlanes > 32)        return "its hardware plane count is out of range";
  if (r.planes     ==  0 || r.planes > r.hwPlanes)  return "its plane count is out of range";
  if (At <uint8_t> (b, 0x4C) > 1 || At <uint8_t> (b, 0x4D) > 1) return "its flags are out of range";
  if (r.extra > r.hwPlanes)                         return "its shared plane count is out of range";
  if (r.flipPlanes >  16)                           return "its flip is out of range";
  if (r.reasons & ~kKnownReasons)                   return "it has unknown refusal bits";
  if (r.outputs    ==  0 || r.outputs > 64)         return "its output count is out of range";

  bool found = false;
  for (uint32_t i = 0; i < r.outputs; i++)
    found |= (At <uint32_t> (b, 0x61A + i * 0x284ull + 0x258) == target);
  if (! found)                                      return "none of its outputs is the display";

  for (const auto& p : r.flip)
  {
    if (p.v [0] < 0 || p.v [0] > 15)                return "a plane id is out of range";

    for (int k = 1; k < 13; k += 4)
    {
      const int32_t *q = &p.v [k];
      for (int i = 0; i < 4; i++)
        if (q [i] < -65536 || q [i] > 65536)        return "a plane rectangle is out of range";
      if (q [2] < q [0] || q [3] < q [1])           return "a plane rectangle is inverted";
    }
  }
  return nullptr;
}

// A saved answer. The driver rewrites the size in the header, so it is not a part of the check.
inline bool IsSavedAnswer (const Buffer& b)
{
  return b.size () == NV_MPO_DIAG_SIZE && At <uint32_t> (b, 0x00) == NV_ESC_MAGIC && Status (b) == 1;
}

// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------
inline void Append (std::string& out, const char* fmt, ...)
{
  va_list args, copy;
  va_start (args, fmt);
  va_copy  (copy, args);
  const int n = vsnprintf (nullptr, 0, fmt, copy);
  va_end   (copy);
  if (n > 0)
  {
    std::vector <char> buf (static_cast <size_t> (n) + 1);
    vsnprintf (buf.data (), buf.size (), fmt, args);
    out.append (buf.data (), static_cast <size_t> (n));
  }
  va_end (args);
}

inline std::string Summary (const Report& r)
{
  std::string s;

  if (r.planes > 1)
  {
    Append (s, "  MPO is available: %u planes offered, %u in use\n", r.planes, r.visible);

    for (const auto& p : r.flip)
    {
      if (p.empty) continue;
      Append (s, "    Plane %u: %d x %d shown at (%d, %d) as %d x %d%s%s\n", p.slot, p.v [3] - p.v [1], p.v [4] - p.v [2],
              p.v [5], p.v [6], p.v [7] - p.v [5], p.v [8] - p.v [6], p.owner.empty () ? "" : ", ", p.owner.c_str ());
    }
    return s;
  }

  if (r.reasons & kReasonGroup)
    Append (s, "  MPO is unavailable: the GPU treats this display as a group of outputs (%u in use)\n"
               "    It likely advertises a mode, such as a high refresh rate, that needs several outputs.\n"
               "    A lower refresh rate may not be enough. Turning off the display's overclock mode may help.\n", r.outputs);
  else if (r.outputs > 1)
    Append (s, "  MPO is unavailable: the GPU uses %u outputs for this one display\n", r.outputs);
  else if (r.reasons != 0)
    Append (s, "  MPO is unavailable:\n");
  else
    Append (s, "  MPO is unavailable, and the driver did not give a reason\n"
               "    Another display may have claimed all planes, MPO may be disabled, or the reason is\n"
               "    one that the driver does not export.\n");

  for (const auto& reason : kReasons)
    if (r.reasons & reason.bit) Append (s, "    - %s (code 0x%02X)\n", reason.text, reason.code);

  return s;
}

inline std::string Details (const Report& r, const Buffer& b)
{
  std::string s;

  Append (s, "  Source                     : %u\n", r.source);
  Append (s, "  Hardware planes of the GPU : %u\n", r.hwPlanes);
  Append (s, "  Planes on this display     : %u\n", r.planes);
  Append (s, "  Refusal bits               : 0x%08X\n", r.reasons);
  Append (s, "  Planes in the last flip    : %u, %u with content\n", r.flipPlanes, r.visible);

  for (const auto& p : r.flip)
  {
    if (p.empty) Append (s, "    Plane %-2u id %d, empty\n", p.slot, p.v [0]);
    else         Append (s, "    Plane %-2u id %d, rects (%d,%d,%d,%d) (%d,%d,%d,%d) (%d,%d,%d,%d)\n", p.slot, p.v [0],
                         p.v [1], p.v [2], p.v [3], p.v [4], p.v [5], p.v [6], p.v [7], p.v [8], p.v [9], p.v [10], p.v [11], p.v [12]);
  }

  for (uint32_t i = 0; i < r.outputs && i < 64; i++)
  {
    const size_t o = 0x61A + i * 0x284ull;
    // The format code disagrees with NVAPI on some displays, so it is left undecoded
    Append (s, "  Output %-2u                  : id 0x%08X, raw format code %u, driver pipes %u\n", i,
            At <uint32_t> (b, o + 0x258), At <uint32_t> (b, o + 0x250), At <uint32_t> (b, o + 0x0D));
  }

  Append (s, "  Display has MPO            : %s\n", r.hasMpo ? "yes" : "no");
  if (r.extraKnown) Append (s, "  Planes beyond the firsts   : %u, for all displays together\n", r.extra);
  return s;
}
