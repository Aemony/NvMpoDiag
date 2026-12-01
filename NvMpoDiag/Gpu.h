// What the answers for all displays of a graphics card say about its hardware planes.
//
// The hardware planes are what NVIDIA calls windows. The total is read from the hardware by the driver, but it
//   does not export how many of them have a scaler. A display with MPO is only given planes that have one, even
//   for a desktop that is not scaled, so the planes given to such displays are the least that there can be.

#pragma once

#include "../NvMpoConfig/MpoRegistry.h"
#include "Report.h"

#include <algorithm>

struct Gpu
{
  std::string name;
  uint64_t    adapterId  = 0;     // Changes when the driver is restarted
  bool        complete   = true;  // All displays answered
  uint32_t    displays   = 0;     // That answered
  uint32_t    mpoDisplays = 0;
  uint32_t    total      = 0;     // Hardware planes, 0 if unknown
  uint32_t    withScaler = 0;     // At least
  uint32_t    offered    = 0;     // To displays with MPO, which can count the same plane more than once
  bool        extraKnown = false;
  uint32_t    extra      = 0;     // Planes beyond the first of each display, for all displays together

  bool        hasRegistry    = false; // The registry was looked at
  bool        registryRead   = false; // ... and could be read
  bool        restartPending = false; // It was changed by NvMpoConfig since the driver started
  mpo::Values registry;           // As stored now
  mpo::Values inEffect;           // From before the changes, if a restart is pending

  void Add (const Report& r)
  {
    displays++;

    // The driver reports a single plane when MPO is off, regardless of the hardware
    if (r.hwPlanes > 1) total = std::max (total, r.hwPlanes);
    if (r.extraKnown) { extraKnown = true; extra = std::max (extra, r.extra); }

    if (! r.hasMpo) return;
    mpoDisplays++;
    offered   += r.planes;
    withScaler = std::max (withScaler, r.planes);
  }

  // Planes that belong to displays with MPO. Only known if all displays answered.
  bool     OwnedKnown (void) const { return complete && extraKnown && mpoDisplays > 0; }
  uint32_t Owned      (void) const { return mpoDisplays + extra; }

  uint32_t WithScaler (void) const
  {
    uint32_t n = withScaler;
    if (mpoDisplays > 0 && extraKnown) n = std::max (n, Owned ());
    return total ? std::min (n, total) : n;
  }

  // Displays were offered more planes than they own together, so they cannot all be used at once
  bool Overlaps (void) const { return OwnedKnown () && offered > Owned (); }
};

inline std::string RegistryText (const Gpu& g)
{
  std::string s;
  if (! g.hasRegistry) return s;

  Append (s, "\n  Registry values%s\n", g.restartPending ? " (changed, and the driver has not been restarted since)" : "");
  if (! g.registryRead) { Append (s, "    Could not be read\n"); return s; }

  auto Hex = [](const std::optional <uint32_t>& v)
  {
    std::string out;
    if (v) Append (out, "0x%X", *v);
    else   out = "not set";
    return out;
  };

  auto Value = [&](const char* name, const std::optional <uint32_t> mpo::Values::* field)
  {
    if (g.restartPending) Append (s, "    %-25s: %-10s  %s\n", name, Hex (g.registry.*field).c_str (), Hex (g.inEffect.*field).c_str ());
    else                  Append (s, "    %-25s: %s\n",        name, Hex (g.registry.*field).c_str ());
  };

  if (g.restartPending) Append (s, "    %-25s  %-10s  %s\n", "", "Stored", "Likely in effect");
  Value ("MpoControl",                &mpo::Values::control);
  Value ("MpoUserControl",            &mpo::Values::userControl);
  Value ("MaxExposedPlanesPerSource", &mpo::Values::maxPlanes);

  // The descriptions only have ASCII characters
  auto Describe = [&](const char* prefix, const mpo::Values& v)
  {
    s += prefix;
    for (wchar_t c : mpo::Describe (v)) s += static_cast <char> (c);
    s += "\n";
  };

  if (g.restartPending && mpo::Describe (g.registry) != mpo::Describe (g.inEffect))
  {
    Describe ("    Stored: ",           g.registry);
    Describe ("    Likely in effect: ", g.inEffect);
  }
  else Describe ("    ", g.registry);
  return s;
}
inline std::string PlanesText (const Gpu& g)
{
  std::string s;
  if (g.displays == 0) return s;

  if (g.total == 0) { Append (s, "  Hardware scanout planes    : unknown, as MPO is off in the driver\n"); return s; }

  Append (s, "  Hardware scanout planes    : %u\n", g.total);

  const bool none  = (g.complete && g.mpoDisplays == 0);
  const bool known = none || (g.OwnedKnown () && g.Owned () <= g.total);

  if (known)
  {
    const uint32_t assigned = none ? 0 : g.Owned ();

    if (none) Append (s, "    Assigned for MPO         : 0\n");
    else      Append (s, "    Assigned for MPO         : %u, to %u display%s\n", assigned, g.mpoDisplays, g.mpoDisplays == 1 ? "" : "s");
    Append (s, "    Other                    : %u\n", g.total - assigned);

    if (assigned < g.total)
      Append (s, "\n  The driver only assigns planes with a scaler to displays with MPO, including for their\n"
                 "  desktop. It does not report how many have one, so some of the others may be usable\n"
                 "  as well.\n");
  }
  else Append (s, "    Assigned for MPO         : unknown\n");

  if (known && g.Overlaps ())
    Append (s, "\n  Displays were offered %u MPO planes in total, as some are offered to more than one\n"
               "  display. They cannot all be used at the same time.\n", g.offered);

  return s;
}

inline std::string Summary (const Gpu& g)
{
  const std::string text = PlanesText (g) + RegistryText (g);
  if (text.empty ()) return text;

  // No empty line between the name and what comes first
  return "\n" + (g.name.empty () ? std::string ("Graphics card") : g.name) + "\n" + (text [0] == '\n' ? text.substr (1) : text);
}
