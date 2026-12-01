// What changed between two runs, for NvMpoMon --watch.

#pragma once

#include "Live.h"

#include <cstring>

namespace watch
{
  struct PlaneChanges
  {
    bool   process  = false; // Another process, or one that only is known now
    bool   shown    = false; // Something else is shown, or elsewhere
    size_t switched = 0;     // Images that are only shown on another plane

    bool Any (void) const { return shown || switched > 0 || process; }
  };

  // What differs between two flips. What else the driver keeps in them, such as ids, does not matter.
  inline PlaneChanges ComparePlanes (const std::vector <Plane>& a, const std::vector <Plane>& b)
  {
    auto Shown = [](const std::vector <Plane>& planes)
    {
      std::vector <const Plane*> out;
      for (const auto& p : planes) if (! p.empty) out.push_back (&p);
      return out;
    };

    PlaneChanges out;
    const auto   x = Shown (a), y = Shown (b);
    out.shown = (x.size () != y.size ());
    for (size_t i = 0; i < x.size () && ! out.shown; i++)
    {
      out.shown     = (memcmp (&x [i]->v [1], &y [i]->v [1], 8 * sizeof (int32_t)) != 0);
      out.switched += (x [i]->slot != y [i]->slot);
      out.process  |= (! y [i]->owner.empty () && x [i]->owner != y [i]->owner);
    }
    return out;
  }

  inline std::string Title (const Result& d)
  {
    return d.name + " (" + d.device + ")";
  }

  inline void Add (std::string& line, const std::string& part)
  {
    line += (line.empty () ? "" : ", ") + part;
  }

  // Empty if nothing changed
  inline std::string Changes (const Result& was, const Result& now)
  {
    std::string line, more;

    if (now.width != was.width || now.height != was.height || now.refresh != was.refresh)
    {
      std::string mode;
      Append (mode, "now at %u x %u @ %u Hz", now.width, now.height, now.refresh);
      Add (line, mode);
    }

    if (now.hasReport && ! was.hasReport)
    {
      Add (line, "the driver answers");
      more = Summary (now.report);
    }
    else if (! now.hasReport && (was.hasReport || now.error != was.error))
    {
      Add (line, "the driver does not answer");
      if (! now.error.empty ()) more = "  " + now.error + "\n";
    }
    else if (now.hasReport)
    {
      const Report &a = was.report, &b = now.report;
      const bool    offer = (a.planes != b.planes), refusal = (a.reasons != b.reasons || a.outputs != b.outputs);
      const auto    changes = ComparePlanes (a.flip, b.flip);
      std::string   text;

      if (offer)                             { Append (text, "%u plane%s offered (was %u)", b.planes, b.planes == 1 ? "" : "s", a.planes); Add (line, text); text.clear (); }
      if (! (a.planes > 1) && ! (b.planes > 1))          { } // Flips without MPO are of no interest
      else if (a.visible != b.visible)       { Append (text, "%u in use (was %u)", b.visible, a.visible);                                  Add (line, text); }
      else if (changes.shown)                  Add (line, "planes moved or resized");
      else if (changes.switched > 0)           Add (line, changes.switched == 1 ? "now on another plane" : "now on other planes");
      else if (changes.process)                Add (line, "processes identified");
      if (refusal && b.planes <= 1)            Add (line, "another reason");

      // Without MPO, the planes are not a part of the summary
      if (! line.empty () && (offer || (b.planes > 1 ? changes.Any () : refusal))) more = Summary (b);
    }

    if (! now.hasReport && now.hasEvents)
    {
      const auto  changes = ComparePlanes (was.events, now.events);
      std::string text;
      if (was.events.size () != now.events.size ())
      {
        Append (text, "%zu plane%s seen (was %zu)", now.events.size (), now.events.size () == 1 ? "" : "s", was.events.size ());
        Add (line, text);
      }
      else if (changes.shown)        Add (line, "planes moved or resized");
      else if (changes.switched > 0) Add (line, changes.switched == 1 ? "now on another plane" : "now on other planes");
      else if (changes.process)      Add (line, "processes identified");

      if (changes.Any ()) for (const auto& p : now.events) more += live::PlaneText (p) + "\n";
    }

    if (now.details.driverOverride != was.details.driverOverride || now.details.windowsOverride != was.details.windowsOverride)
      Add (line, "EDID overrides changed, and may need a restart");

    const WindowsMpo &x = was.windows, &y = now.windows;
    if (x.known != y.known || x.planes != y.planes || x.caps != y.caps || x.rgb != y.rgb || x.yuv != y.yuv)
    {
      Add (line, "Windows reports something else");
      more += Summary (y, now.hasReport ? &now.report : nullptr, false);
      if (y.known) Append (more, "    Raw: %u planes, %u RGB, %u YUV, capabilities 0x%08X\n", y.planes, y.rgb, y.yuv, y.caps);
    }

    return line.empty () ? line : Title (now) + ": " + line + "\n" + more;
  }

  inline std::string Changes (const Gpu& was, const Gpu& now)
  {
    std::string line, text;

    const bool known = (now.displays > 0 && now.OwnedKnown ()), knew = (was.displays > 0 && was.OwnedKnown ());
    if (known && (! knew || now.Owned () != was.Owned () || now.mpoDisplays != was.mpoDisplays || now.offered != was.offered))
    {
      Append (text, "%u planes assigned for MPO", now.Owned ());
      if (knew && now.Owned () != was.Owned ()) Append (text, " (was %u)", was.Owned ());
      Append (text, ", to %u display%s, %u offered in total", now.mpoDisplays, now.mpoDisplays == 1 ? "" : "s", now.offered);
      Add (line, text);
    }
    else if (knew && now.complete && now.displays > 0 && now.mpoDisplays == 0) Add (line, "no planes assigned for MPO");
    else if (knew && ! known)                                                  Add (line, "planes assigned for MPO are unknown");

    if (now.registryRead != was.registryRead || now.registry != was.registry || now.restartPending != was.restartPending)
      Add (line, now.restartPending ? "registry values changed, the driver must be restarted" : "registry values changed or applied");

    return line.empty () ? line : now.name + ": " + line + "\n";
  }

  // Empty if nothing changed
  inline std::string Changes (const Run& was, const Run& now)
  {
    std::string s;

    if (was.displayPower != now.displayPower && now.displayPower)
    {
      if (*now.displayPower == 0)                           s += "The displays were turned off to save power\n";
      else if (was.displayPower && *was.displayPower == 0)  s += "The displays were turned on\n";
    }

    if (was.settings.disableOverlays != now.settings.disableOverlays || was.settings.overlayTestMode != now.settings.overlayTestMode)
    {
      // Neither of the two is applied at once
      const std::string text = SettingsText (now.settings, std::nullopt);
      s += "Settings of Windows were changed, and are applied after a restart\n" + text;
    }

    auto FindDisplay = [](const Run& r, const std::string& device) -> const Result*
    {
      for (const auto& d : r.displays) if (d.device == device) return &d;
      return nullptr;
    };
    auto FindGpu = [](const Run& r, uint64_t id) -> const Gpu*
    {
      for (const auto& g : r.gpus) if (g.adapterId == id) return &g;
      return nullptr;
    };

    for (const auto& g : now.gpus)
      if (! FindGpu (was, g.adapterId)) s += g.name + ": the driver was started\n";

    for (const auto& d : was.displays)
      if (! FindDisplay (now, d.device)) s += Title (d) + ": no longer active\n";

    for (const auto& d : now.displays)
    {
      const Result* old = FindDisplay (was, d.device);
      if (old && old->monitor == d.monitor) { s += Changes (*old, d); continue; }

      Append (s, "%s: active at %u x %u @ %u Hz\n", Title (d).c_str (), d.width, d.height, d.refresh);
      if (d.hasReport)               s += Summary (d.report);
      else if (! d.error.empty ())   s += "  " + d.error + "\n";
      s += Summary (d.windows, d.hasReport ? &d.report : nullptr, false);
    }

    for (const auto& g : now.gpus)
      if (const Gpu* old = FindGpu (was, g.adapterId)) s += Changes (*old, g);
      else if (g.OwnedKnown () && g.displays > 0)      s += Changes (Gpu (), g);

    if (now.error != was.error && ! now.error.empty ()) s += now.error + "\n";
    return s;
  }
}
