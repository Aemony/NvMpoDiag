// JSON output.
//
// "format" is raised when something is removed or changes meaning. Additions do not raise it.

#pragma once

#include "Gpu.h"
#include "Monitor.h"
#include "Report.h"
#include "WindowsMpo.h"

constexpr int kJsonFormat = 1;

// A display, and what came of asking the driver about it
struct Result
{
  std::string name, monitor, device;             // UTF-8
  uint32_t    width = 0, height = 0, refresh = 0; // As reported by Windows
  uint32_t    source = 0, target = 0;
  int         gpu = -1;                          // Index into Run::gpus, negative if unknown
  std::string error;                             // Empty if there is a report
  bool        hasReport = false;
  Report      report;
  Buffer      answer;                            // Empty if there is none
  monitor::Details details;
  WindowsMpo  windows;                           // What Windows reports
  bool        hasEvents = false;                 // Without a report, NvMpoMon looks for planes in events of Windows
  std::vector <Plane> events;                    // Planes that were seen in those. Others may be in use as well.
};

struct Run
{
  std::string          version;                  // Of this application
  std::string          driver;
  std::string          windows;                  // Build number
  bool                 verified = false;
  std::string          error;                    // Set if the driver could not be asked
  bool                 hasSettings = false;      // The settings and power state were looked at
  WindowsSettings      settings;
  std::optional <uint32_t> displayPower;         // 0 = off, 1 = on, 2 = dimmed
  std::vector <Gpu>    gpus;
  std::vector <Result> displays;
};

inline std::string JsonString (const std::string& in)
{
  std::string out = "\"";
  for (size_t i = 0; i < in.size (); )
  {
    const unsigned char c = static_cast <unsigned char> (in [i]);

    if (c == '"' || c == '\\') { out += '\\'; out += static_cast <char> (c); i++; continue; }
    if (c < 0x20 || c == 0x7F) { Append (out, "\\u%04x", c);                 i++; continue; }
    if (c < 0x80)              { out += static_cast <char> (c);              i++; continue; }

    // Copy valid UTF-8 and replace everything else, so that the output always is valid
    size_t   n  = (c >= 0xC2 && c <= 0xDF) ? 2 : (c >= 0xE0 && c <= 0xEF) ? 3 : (c >= 0xF0 && c <= 0xF4) ? 4 : 0;
    bool     ok = (n != 0 && n <= in.size () - i);
    uint32_t cp = (n == 2) ? (c & 0x1F) : (n == 3) ? (c & 0x0F) : (c & 0x07);
    for (size_t k = 1; ok && k < n; k++)
    {
      const unsigned char d = static_cast <unsigned char> (in [i + k]);
      ok = ((d & 0xC0) == 0x80);
      cp = (cp << 6) | (d & 0x3F);
    }
    ok = ok && ! (n == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) && ! (n == 4 && (cp < 0x10000 || cp > 0x10FFFF));

    if (ok) { out.append (in, i, n); i += n; }
    else    { out += "\\ufffd";      i += 1; }
  }
  return out + "\"";
}

inline void JsonRect (std::string& s, const int32_t* q)
{
  Append (s, "{ \"left\": %d, \"top\": %d, \"right\": %d, \"bottom\": %d }", q [0], q [1], q [2], q [3]);
}

inline std::string JsonError (const std::string& error)
{
  return error.empty () ? "null" : JsonString (error);
}

inline std::string ToJson (const Run& run)
{
  std::string s;

  Append (s, "{\n  \"format\": %d,\n", kJsonFormat);
  s += "  \"version\": "  + JsonString (run.version) + ",\n";
  s += "  \"driver\": "   + (run.driver.empty () ? std::string ("null") : JsonString (run.driver)) + ",\n";
  s += "  \"windows\": "  + (run.windows.empty () ? std::string ("null") : JsonString (run.windows)) + ",\n";
  s += std::string ("  \"verified\": ") + (run.verified ? "true" : "false") + ",\n";
  s += "  \"error\": "    + JsonError (run.error) + ",\n";

  auto Number = [](bool known, uint32_t n) { return known ? std::to_string (n) : std::string ("null"); };

  if (run.hasSettings)
  {
    s += "  \"windowsSettings\": { \"disableOverlays\": " + Number (run.settings.disableOverlays.has_value (), run.settings.disableOverlays.value_or (0)) +
         ", \"overlayTestMode\": " + Number (run.settings.overlayTestMode.has_value (), run.settings.overlayTestMode.value_or (0)) +
         ", \"mpoTurnedOff\": " + (run.settings.MpoOff () ? "true" : "false") + " },\n";
    s += std::string ("  \"displaysOff\": ") + (! run.displayPower ? "null" : *run.displayPower == 0 ? "true" : "false") + ",\n";
  }
  else s += "  \"windowsSettings\": null,\n  \"displaysOff\": null,\n";

  s += "  \"gpus\": [";

  for (size_t i = 0; i < run.gpus.size (); i++)
  {
    const Gpu& g = run.gpus [i];
    const bool scaler = (g.WithScaler () > 0);

    s += (i ? ",\n    {\n" : "\n    {\n");
    s += "      \"name\": " + JsonString (g.name) + ",\n";
    s += "      \"mpoPlanes\": "             + Number (g.OwnedKnown (), g.Owned ()) + ",\n";
    s += std::string ("      \"offersOverlap\": ") + (g.Overlaps () ? "true" : "false") + ",\n";
    s += "      \"hardwarePlanes\": "        + Number (g.total != 0, g.total) + ",\n";
    s += "      \"withScalerAtLeast\": "     + Number (scaler, g.WithScaler ()) + ",\n";
    s += "      \"withoutScalerAtMost\": "   + Number (scaler && g.total != 0, g.total - std::min (g.total, g.WithScaler ())) + ",\n";

    if (! g.registryRead) { s += "      \"registry\": null\n    }"; continue; }

    auto Optional = [&](const std::optional <uint32_t>& v) { return Number (v.has_value (), v.value_or (0)); };
    s += "      \"registry\": {\n";
    s += "        \"mpoControl\": "                + Optional (g.registry.control)     + ",\n";
    s += "        \"mpoUserControl\": "            + Optional (g.registry.userControl) + ",\n";
    s += "        \"maxExposedPlanesPerSource\": " + Optional (g.registry.maxPlanes)   + ",\n";
    s += std::string ("        \"restartPending\": ") + (g.restartPending ? "true" : "false") + ",\n";

    // The same as the stored ones, unless a restart is pending
    const mpo::Values& active = g.restartPending ? g.inEffect : g.registry;
    s += "        \"likelyInEffect\": { \"mpoControl\": " + Optional (active.control) + ", \"mpoUserControl\": " + Optional (active.userControl) +
         ", \"maxExposedPlanesPerSource\": " + Optional (active.maxPlanes) + " }\n      }\n    }";
  }

  s += run.gpus.empty () ? "],\n" : "\n  ],\n";
  s += "  \"displays\": [";

  for (size_t i = 0; i < run.displays.size (); i++)
  {
    const Result& d = run.displays [i];

    s += (i ? ",\n    {\n" : "\n    {\n");
    s += "      \"name\": "    + JsonString (d.name)    + ",\n";
    s += "      \"monitor\": " + JsonString (d.monitor) + ",\n";
    s += "      \"device\": "  + JsonString (d.device)  + ",\n";
    s += "      \"gpu\": " + Number (d.gpu >= 0, static_cast <uint32_t> (d.gpu)) + ",\n";
    Append (s, "      \"source\": %u,\n      \"target\": %u,\n", d.source, d.target);
    Append (s, "      \"mode\": { \"width\": %u, \"height\": %u, \"refresh\": %u },\n", d.width, d.height, d.refresh);
    s += "      \"error\": " + JsonError (d.error) + ",\n";

    if (const WindowsMpo& w = d.windows; w.known)
    {
      auto Factor = [&](float f) { std::string out; if (std::isfinite (f)) Append (out, "%.3f", f); else out = "null"; return out; };
      Append (s, "      \"windowsMpo\": { \"maxPlanes\": %u, \"maxRgbPlanes\": %u, \"maxYuvPlanes\": %u, ", w.planes, w.rgb, w.yuv);
      s += "\"maxStretch\": " + Factor (w.stretch) + ", \"maxShrink\": " + Factor (w.shrink);
      Append (s, ", \"capabilityBits\": %u, \"capabilities\": [", w.caps);
      bool sep = false;
      for (const char* name : CapNames (w)) { s += (sep ? ", " : "") + JsonString (name); sep = true; }
      s += "] },\n";
    }
    else s += "      \"windowsMpo\": null,\n";

    const auto& fast = d.details.fastest;
    if (fast.Rate () > 0) Append (s, "      \"fastestMode\": { \"width\": %u, \"height\": %u, \"refresh\": %u },\n", fast.width, fast.height, fast.refresh);
    else                  s += "      \"fastestMode\": null,\n";
    s += std::string ("      \"edidOverrides\": { \"driver\": ") + (d.details.driverOverride ? "true" : "false") + ", \"windows\": " +
         (d.details.windowsOverride ? "true" : "false") + " },\n";

    if (! d.hasReport) { s += "      \"mpo\": null\n    }"; continue; }

    const Report& r = d.report;
    s += std::string ("      \"mpo\": {\n        \"available\": ") + (r.planes > 1 ? "true" : "false") + ",\n";
    Append (s, "        \"planesOffered\": %u,\n        \"planesInUse\": %u,\n", r.planes, r.visible);
    Append (s, "        \"outputs\": %u,\n        \"refusalBits\": %u,\n        \"refusals\": [", r.outputs, r.reasons);

    bool first = true;
    for (const auto& reason : kReasons)
    {
      if (! (r.reasons & reason.bit)) continue;
      Append (s, "%s{ \"code\": %u, \"text\": ", first ? " " : ", ", reason.code);
      s += JsonString (reason.text) + " }";
      first = false;
    }
    s += first ? "],\n        \"planes\": [" : " ],\n        \"planes\": [";

    for (size_t k = 0; k < r.flip.size (); k++)
    {
      const Plane& p = r.flip [k];
      Append (s, "%s          { \"slot\": %u, \"id\": %d, \"empty\": %s, \"source\": ", k ? ",\n" : "\n", p.slot, p.v [0], p.empty ? "true" : "false");
      JsonRect (s, &p.v [1]);
      s += ", \"destination\": ";
      JsonRect (s, &p.v [5]);
      s += " }";
    }
    s += r.flip.empty () ? "]\n      }\n    }" : "\n        ]\n      }\n    }";
  }

  s += run.displays.empty () ? "]\n}\n" : "\n  ]\n}\n";
  return s;
}
