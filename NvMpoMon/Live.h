// The current state as a screen that is redrawn, for the live view of NvMpoMon.

#pragma once

#include "../NvMpoDiag/Json.h"

#include <string>
#include <vector>

namespace live
{
  typedef std::vector <std::string> Lines;

  inline void AddLines (Lines& out, const std::string& text)
  {
    for (size_t i = 0; i < text.size (); )
    {
      const size_t end = text.find ('\n', i);
      out.push_back (text.substr (i, end == std::string::npos ? end : end - i));
      if (end == std::string::npos) break;
      i = end + 1;
    }
  }

  inline std::string PlaneText (const Plane& p)
  {
    const int w = p.v [3] - p.v [1], h = p.v [4] - p.v [2], x = p.v [7] - p.v [5], y = p.v [8] - p.v [6];

    std::string s;
    Append (s, "    Plane %u: %d x %d at (%d, %d)", p.slot, w, h, p.v [5], p.v [6]);
    if (x != w || y != h)
    {
      Append (s, ", scaled to %d x %d", x, y);
      if (w > 0 && h > 0)
      {
        const double sx = static_cast <double> (x) / w, sy = static_cast <double> (y) / h;
        if (sx - sy < 0.005 && sy - sx < 0.005) Append (s, " (%.2fx)", sx);
        else                                    Append (s, " (%.2fx by %.2fx)", sx, sy);
      }
    }
    if (! p.owner.empty ()) s += ", " + p.owner;
    return s;
  }

  // Whether planes of events are counted. Without MPO, there may be no events.
  inline bool CountsEvents (const Result& d)
  {
    return ! d.hasReport && d.hasEvents && (! d.windows.known || d.windows.planes > 1 || ! d.events.empty ());
  }

  // The note is optional
  inline Lines View (const Run& run, const std::string& title, const std::string& note = "")
  {
    Lines out = { title };
    if (! note.empty ()) out.push_back (note);
    AddLines (out, SettingsText (run.settings, run.displayPower));
    if (! run.error.empty ()) out.push_back (run.error);
    for (const auto& d : run.displays)
      if (CountsEvents (d)) { out.push_back ("Planes that are seen come from events of Windows. Those with a still image may be missing."); break; }

    for (const auto& d : run.displays)
    {
      std::string s;
      Append (s, "%s (%s), %u x %u @ %u Hz", d.name.c_str (), d.device.c_str (), d.width, d.height, d.refresh);

      if (d.hasReport && d.report.planes > 1) Append (s, ": %u of %u planes in use", d.report.visible, d.report.planes);
      if (! d.hasReport)
      {
        const bool count = CountsEvents (d);
        if (count) Append (s, ": %zu plane%s seen", d.events.size (), d.events.size () == 1 ? "" : "s");

        if (d.windows.known && d.windows.planes > 1) Append (s, "%s Windows offers %u", count ? "," : ":", d.windows.planes);
        else if (d.windows.known)                    Append (s, "%s Windows offers no MPO", count ? "," : ":");
      }
      out.push_back ("");
      out.push_back (s);

      if (! d.hasReport)
      {
        if (! d.error.empty ()) out.push_back ("  " + d.error);
        for (const auto& p : d.events) out.push_back (PlaneText (p));
      }
      else if (d.report.planes <= 1)    AddLines (out, Summary (d.report)); // Why not
      else for (const auto& p : d.report.flip) if (! p.empty) out.push_back (PlaneText (p));
    }

    for (size_t i = 0; i < run.gpus.size (); i++)
    {
      const Gpu& g = run.gpus [i];
      if (! g.OwnedKnown () || g.displays == 0) continue;

      uint32_t used = 0;
      for (const auto& d : run.displays)
        if (d.gpu == static_cast <int> (i) && d.hasReport && d.report.planes > 1) used += d.report.visible;

      std::string s = g.name;
      Append (s, ": %u planes assigned for MPO to %u display%s, %u in use", g.Owned (), g.mpoDisplays, g.mpoDisplays == 1 ? "" : "s", used);
      out.push_back ("");
      out.push_back (s);
    }
    return out;
  }

  // Cuts a line to a number of characters. Names come from displays, so control characters are not passed on.
  inline std::string Cut (const std::string& line, size_t width)
  {
    std::string out;
    size_t      n = 0;
    for (const char ch : line)
    {
      const unsigned char c = static_cast <unsigned char> (ch);
      if ((c & 0xC0) != 0x80 && n++ == width) break; // Not a continuation of a UTF-8 character
      out += (c < 0x20 || c == 0x7F) ? '?' : ch;
    }
    return out;
  }

  // Draws over what is on the screen, without clearing it first as that flickers
  inline std::string Frame (const Lines& lines, size_t width, size_t height)
  {
    std::string out = "\x1b[H";
    if (width == 0 || height == 0) return out;

    const bool   fits = (lines.size () <= height);
    const size_t n    = fits ? lines.size () : height - 1;

    for (size_t i = 0; i < n; i++)
    {
      if (i > 0) out += "\r\n";
      // Erased before it is written, as a full line leaves the cursor on its last character
      out += "\x1b[K" + Cut (lines [i], width);
    }
    if (! fits)
    {
      std::string more;
      Append (more, "... %zu more lines, enlarge the window to see them", lines.size () - n);
      out += std::string (n > 0 ? "\r\n" : "") + "\x1b[K" + Cut (more, width);
    }
    else if (n < height) out += "\r\n\x1b[J"; // Lines that are no longer there
    return out;
  }
}
