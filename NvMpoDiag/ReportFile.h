// Files with everything that is known, for bug reports.
//
// Answers are stored as rows of hexadecimal bytes, without those that only have zeros, so that the file
//   remains readable. It may be edited, or come from somebody else, so nothing in it is trusted.

#pragma once

#include "Report.h"

#include <algorithm>

namespace reportfile
{
  constexpr char   kHeader []  = "NvMpoDiag report";
  constexpr char   kAnswer []  = "--- Answer ";
  constexpr size_t kMaxAnswers = 64;
  constexpr size_t kMaxSize    = 8 * 1024 * 1024;

  inline std::string FromAnswer (const std::string& device, const Buffer& b)
  {
    std::string s;
    Append (s, "\n%s%zu ", kAnswer, b.size ());
    s += device + " ---\n";

    for (size_t row = 0; row < b.size (); row += 16)
    {
      const size_t end = (b.size () - row < 16) ? b.size () : row + 16;
      bool         any = false;
      for (size_t i = row; i < end; i++) any |= (b [i] != 0);
      if (! any) continue;

      Append (s, "%05zX ", row);
      for (size_t i = row; i < end; i++) Append (s, "%02X", b [i]);
      s += "\n";
    }
    return s;
  }

  inline bool IsReport (const std::string& text)
  {
    return text.compare (0, sizeof (kHeader) - 1, kHeader) == 0;
  }

  // A hexadecimal number of digits only
  inline bool ParseHex (const std::string& s, size_t& out)
  {
    if (s.empty () || s.size () > 8) return false;
    out = 0;
    for (char c : s)
    {
      const int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
      if (d < 0) return false;
      out = out * 16 + static_cast <size_t> (d);
    }
    return true;
  }

  // Fills the answer from a row, which must be within it
  inline bool ParseRow (const std::string& line, Buffer& b)
  {
    const size_t space = line.find (' ');
    size_t       off   = 0;
    if (space == std::string::npos || ! ParseHex (line.substr (0, space), off)) return false;

    const std::string hex = line.substr (space + 1);
    if (hex.empty () || hex.size () % 2 != 0 || hex.size () > 32 || off > b.size () || hex.size () / 2 > b.size () - off) return false;

    for (size_t i = 0; i < hex.size () / 2; i++)
    {
      size_t v = 0;
      if (! ParseHex (hex.substr (2 * i, 2), v)) return false;
      b [off + i] = static_cast <uint8_t> (v);
    }
    return true;
  }

  // False if an answer is damaged
  inline bool ToAnswers (const std::string& text, std::vector <Buffer>& out)
  {
    bool inside = false;

    for (size_t pos = 0; pos < text.size (); )
    {
      const size_t end  = std::min (text.find ('\n', pos), text.size ());
      std::string  line = text.substr (pos, end - pos);
      pos = end + 1;
      while (! line.empty () && (line.back () == '\r' || line.back () == ' ' || line.back () == '\t')) line.pop_back ();

      if (line.compare (0, sizeof (kAnswer) - 1, kAnswer) == 0)
      {
        // All answers have the same size
        const std::string size = std::to_string (NV_MPO_DIAG_SIZE) + " ";
        if (line.compare (sizeof (kAnswer) - 1, size.size (), size) != 0 || out.size () >= kMaxAnswers) return false;
        out.emplace_back (NV_MPO_DIAG_SIZE, static_cast <uint8_t> (0));
        inside = true;
      }
      else if (line.empty ())                                inside = false;
      else if (inside && ! ParseRow (line, out.back ()))     return false;
    }
    return true;
  }
}
