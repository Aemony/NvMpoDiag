// Tests of what can be tested without an NVIDIA driver. Registry tests use a key below HKCU that is removed again.

#include "../Common/Adapter.h"
#include "../NvMpoConfig/MpoRegistry.h"
#include "../NvMpoDiag/DriverFile.h"
#include "../NvMpoDiag/Json.h"
#include "../NvMpoDiag/Monitor.h"
#include "../NvMpoDiag/Report.h"
#include "../NvMpoDiag/ReportFile.h"
#include "../NvMpoMon/Live.h"
#include "../NvMpoMon/Processes.h"
#include "../NvMpoMon/Watch.h"
#include "../NvMpoDiag/WindowsMpo.h"

#pragma comment (lib, "advapi32.lib")
#pragma comment (lib, "user32.lib")

static int g_checks = 0, g_failures = 0;

#define CHECK(expr) do { g_checks++; if (! (expr)) { g_failures++; printf ("FAILED %s(%d): %s\n", __FUNCTION__, __LINE__, #expr); } } while (0)

template <typename T> static void Put (std::vector <uint8_t>& b, size_t off, T v) { memcpy (b.data () + off, &v, sizeof (v)); }

static bool Has (const std::string& s, const char* what) { return s.find (what) != std::string::npos; }

// ---------------------------------------------------------------------------
// Answers
// ---------------------------------------------------------------------------
static void PutPlane (Buffer& b, uint32_t slot, int32_t id, int32_t l, int32_t t, int32_t r, int32_t bt)
{
  const size_t o = 0xA74F + slot * 0x34ull;
  Put (b, o, id);
  for (int k = 0; k < 3; k++) {
    Put (b, o +  4 + k * 16, l); Put (b, o +  8 + k * 16, t);
    Put (b, o + 12 + k * 16, r); Put (b, o + 16 + k * 16, bt);
  }
}

// A display with 3 of 8 planes offered, showing the desktop, a window and an empty plane
static Buffer GoodAnswer (void)
{
  Buffer b = MakeRequest (0x1100);
  Put <int32_t>  (b, 0x2C, 1);
  Put <uint32_t> (b, 0x3C, 1);
  Put <uint32_t> (b, 0x40, 8);
  Put <uint32_t> (b, 0x44, 3);
  Put <uint32_t> (b, 0x48, 2);
  Put <uint8_t>  (b, 0x4C, 1);
  Put <uint8_t>  (b, 0x4D, 1);
  Put <uint32_t> (b, 0x616, 1);
  Put <uint32_t> (b, 0x61A + 0x258, 0x1100);
  Put <uint32_t> (b, 0xA74B, 3);
  PutPlane (b, 0, 0, 0, 0, 3840, 2160);
  PutPlane (b, 1, 1, 96, 190, 1637, 1139);
  Put <int32_t> (b, 0xA74F + 2 * 0x34, 2);
  return b;
}

static const Expected kWin = { 1, 0x1100 };

template <typename T> static const char* Altered (size_t off, T v)
{
  Buffer b = GoodAnswer ();
  Put (b, off, v);
  return Distrust (b, Parse (b), &kWin);
}

static void TestAnswers (void)
{
  const Buffer b = GoodAnswer ();
  const Report r = Parse (b);

  CHECK (b.size () == 0xAAAF && IsSavedAnswer (b));
  CHECK (Distrust (b, r, &kWin) == nullptr && Distrust (b, r, nullptr) == nullptr);
  CHECK (r.planes == 3 && r.hwPlanes == 8 && r.outputs == 1 && r.reasons == 0 && r.flipPlanes == 3);
  CHECK (r.flip.size () == 3 && r.visible == 2 && r.flip [2].empty);
  CHECK (r.hasMpo && r.extraKnown && r.extra == 2);

  Buffer stale = b;
  Put <uint8_t> (stale, 0x4C, 0); // The shared count is not valid
  CHECK (! Parse (stale).extraKnown && Parse (stale).extra == 0);

  const Expected otherSource = { 0, 0x1100 }, otherTarget = { 1, 0x1101 };
  CHECK (Distrust (b, r, &otherSource) && Distrust (b, r, &otherTarget));

  CHECK (Altered <uint32_t> (0x00, 1));
  CHECK (Altered <uint32_t> (0x10, 0x06000012));
  CHECK (Altered <uint32_t> (0x30, 6));
  CHECK (Altered <uint32_t> (0x34, 0));
  CHECK (Altered <uint32_t> (0x38, 5));
  CHECK (Altered <uint32_t> (0x3C, 99));
  CHECK (Altered <uint32_t> (0x40, 0)  && Altered <uint32_t> (0x40, 33));
  CHECK (Altered <uint32_t> (0x44, 0)  && Altered <uint32_t> (0x44, 9));
  CHECK (Altered <uint32_t> (0x4E, 0x10) && Altered <uint32_t> (0x4E, 0x1000) && Altered <uint32_t> (0x4E, 0x80000000));
  CHECK (! Altered <uint32_t> (0x4E, 0xFEF));
  CHECK (Altered <uint32_t> (0x616, 0) && Altered <uint32_t> (0x616, 65) && Altered <uint32_t> (0x616, 0xFFFFFFFF));
  CHECK (Altered <uint32_t> (0x61A + 0x258, 0x1200));
  CHECK (Altered <uint32_t> (0x48, 9)  && ! Altered <uint32_t> (0x48, 8));
  CHECK (Altered <uint8_t>  (0x4C, 2)  && Altered <uint8_t> (0x4D, 2) && ! Altered <uint8_t> (0x4C, 0) && ! Altered <uint8_t> (0x4D, 0));
  CHECK (Altered <uint32_t> (0xA74B, 17));
  CHECK (Altered <int32_t>  (0xA74F, -1) && Altered <int32_t> (0xA74F, 16));
  CHECK (Altered <int32_t>  (0xA753, 70000) && Altered <int32_t> (0xA753, 5000) && Altered <int32_t> (0xA757, 3000));

  Buffer small (100, 0);
  CHECK (! IsSavedAnswer (small) && Distrust (small, Parse (small), nullptr));
  CHECK (At <uint32_t> (small, 98) == 0 && At <uint32_t> (small, static_cast <size_t> (-2)) == 0);
  CHECK (! IsSavedAnswer (MakeRequest (1)));
}

static std::string SummaryOf (uint32_t planes, uint32_t reasons, uint32_t outputs)
{
  Buffer b = GoodAnswer ();
  Put (b, 0x44, planes); Put (b, 0x4E, reasons); Put (b, 0x616, outputs);
  return Summary (Parse (b));
}

static void TestText (void)
{
  std::string s = SummaryOf (3, 0, 1);
  CHECK (Has (s, "MPO is available: 3 planes offered, 2 in use") && ! Has (s, "GPU has"));
  CHECK (Has (s, "Plane 1: 1541 x 949 shown at (96, 190) as 1541 x 949") && ! Has (s, "Plane 2"));

  for (uint32_t outputs : { 1u, 2u }) {
    s = SummaryOf (1, 0x80, outputs);
    CHECK (Has (s, "group of outputs") && Has (s, "code 0x11") && Has (s, outputs == 1 ? "(1 in use)" : "(2 in use)"));
  }
  s = SummaryOf (1, 0x240, 1);
  CHECK (Has (s, "code 0x10") && Has (s, "code 0x13") && ! Has (s, "code 0x11"));
  CHECK (Has (SummaryOf (1, 0, 2), "uses 2 outputs"));
  CHECK (Has (SummaryOf (1, 0, 1), "did not give a reason"));

  const Buffer b = GoodAnswer ();
  s = Details (Parse (b), b);
  CHECK (Has (s, "3, 2 with content") && Has (s, "id 2, empty") && Has (s, "id 0x00001100"));
}

// ---------------------------------------------------------------------------
// Graphics cards
// ---------------------------------------------------------------------------
static Report Offer (uint32_t planes, uint32_t extra, bool mpo = true, uint32_t hw = 8, bool extraKnown = true)
{
  Report r;
  r.planes = planes; r.hwPlanes = hw; r.hasMpo = mpo; r.extraKnown = extraKnown; r.extra = extraKnown ? extra : 0; r.outputs = 1;
  return r;
}

static Gpu Card (const std::vector <Report>& reports, bool complete = true)
{
  Gpu g;
  g.name = "Card";
  g.complete = complete;
  for (const auto& r : reports) g.Add (r);
  return g;
}

static void TestGpu (void)
{
  // Dynamic sharing: both are offered 3, but own 2 each
  Gpu g = Card ({ Offer (3, 2), Offer (3, 2) });
  CHECK (g.OwnedKnown () && g.Owned () == 4 && g.WithScaler () == 4 && g.Overlaps () && g.total == 8);
  std::string s = Summary (g);
  CHECK (Has (s, "Hardware scanout planes    : 8\n") && Has (s, "Assigned for MPO         : 4, to 2 displays\n") && Has (s, "Other                    : 4\n"));
  CHECK (Has (s, "were offered 6 MPO planes") && Has (s, "including for their\n  desktop") && Has (s, "does not report how many"));

  // Fixed split: nothing overlaps
  g = Card ({ Offer (2, 2), Offer (2, 2) });
  CHECK (g.Owned () == 4 && ! g.Overlaps () && ! Has (Summary (g), "offered") && Has (Summary (g), ": 4, to 2 displays"));

  // No sharing: one display has all planes, and the other has none of them
  g = Card ({ Offer (4, 3), Offer (1, 3, false) });
  CHECK (g.Owned () == 4 && g.mpoDisplays == 1 && g.WithScaler () == 4 && ! g.Overlaps () && Has (Summary (g), ": 4, to 1 display\n"));

  // One of them is refused, and the other is limited to 3
  g = Card ({ Offer (3, 2), Offer (1, 2, false) });
  CHECK (g.Owned () == 3 && g.WithScaler () == 3 && Has (Summary (g), ": 3, to 1 display\n") && Has (Summary (g), "Other                    : 5\n"));

  // A display that did not answer leaves only the lower bound
  g = Card ({ Offer (3, 2) }, false);
  CHECK (! g.OwnedKnown () && ! g.Overlaps () && g.WithScaler () == 3 && Has (Summary (g), "Assigned for MPO         : unknown\n") && ! Has (Summary (g), "Other"));

  // The shared count is not valid
  g = Card ({ Offer (3, 7, true, 8, false), Offer (2, 7, true, 8, false) });
  CHECK (! g.OwnedKnown () && g.WithScaler () == 3 && Has (Summary (g), "Assigned for MPO         : unknown\n"));

  // MPO is off in the driver
  g = Card ({ Offer (1, 0, false, 1), Offer (1, 0, false, 1) });
  CHECK (g.total == 0 && ! g.OwnedKnown () && Has (Summary (g), "unknown, as MPO is off"));

  // MPO is on, but refused on all displays
  g = Card ({ Offer (1, 0, false) });
  CHECK (g.WithScaler () == 0 && Has (Summary (g), "Assigned for MPO         : 0\n") && Has (Summary (g), "Other                    : 8\n"));

  g = Card ({ Offer (1, 0, false) }, false);
  CHECK (Has (Summary (g), "Assigned for MPO         : unknown\n"));

  // All planes have a scaler
  g = Card ({ Offer (4, 3, true, 4) });
  CHECK (g.WithScaler () == 4 && Has (Summary (g), "Other                    : 0\n") && ! Has (Summary (g), "scaler"));

  // Never more than there are
  g = Card ({ Offer (3, 3, true, 3), Offer (3, 3, true, 3) });
  CHECK (g.WithScaler () == 3 && Has (Summary (g), "Assigned for MPO         : unknown\n") && ! Has (Summary (g), "offered"));

  CHECK (Summary (Gpu { }).empty ());

  // Registry values
  g = Card ({ Offer (3, 2), Offer (3, 2) });
  CHECK (! Has (Summary (g), "Registry"));
  g.hasRegistry = true;
  CHECK (Has (Summary (g), "Registry values\n    Could not be read\n"));
  g.registryRead = true;
  CHECK (Has (Summary (g), "MpoControl               : not set\n") && Has (Summary (g), "MpoUserControl           : not set\n") &&
         Has (Summary (g), "MaxExposedPlanesPerSource: not set\n") && Has (Summary (g), "Driver default."));
  g.registry.control = 3; g.registry.userControl = 0xD; g.registry.maxPlanes = 4;
  CHECK (Has (Summary (g), "MpoControl               : 0x3\n") && Has (Summary (g), "MpoUserControl           : 0xD\n") &&
         Has (Summary (g), "MaxExposedPlanesPerSource: 0x4\n") && Has (Summary (g), "can borrow planes"));
  CHECK (! Has (Summary (g), "restarted"));
  CHECK (! Has (Summary (g), "in effect") && ! Has (Summary (g), "Stored"));

  // A restart is pending
  g.restartPending = true;
  g.inEffect.userControl = 0x5;
  s = Summary (g);
  CHECK (Has (s, "the driver has not been restarted") && Has (s, "Assigned for MPO"));
  CHECK (Has (s, "\n                               Stored      Likely in effect\n"));
  CHECK (Has (s, "MpoControl               : 0x3         not set\n") && Has (s, "MpoUserControl           : 0xD         0x5\n") &&
         Has (s, "MaxExposedPlanesPerSource: 0x4         not set\n"));
  CHECK (Has (s, "Stored: MPO is on for several displays. Displays can borrow") && Has (s, "Likely in effect: Driver default."));

  // The same mode is only described once
  g.inEffect = g.registry;
  g.inEffect.maxPlanes.reset ();
  s = Summary (g);
  CHECK (Has (s, "MaxExposedPlanesPerSource: 0x4         not set\n") && ! Has (s, "Stored: ") && Has (s, "    MPO is on for several displays."));

  Gpu only;                       // Nothing was asked of the driver
  only.hasRegistry = only.registryRead = true;
  CHECK (Summary (only).find ("\nGraphics card\n  Registry values\n") == 0);

  CHECK (mpo::BaselinePath (L"SYSTEM\\Class\\{x}\\0006") == L"SOFTWARE\\NvMpoConfig\\SinceBoot\\0006");
}

// ---------------------------------------------------------------------------
// JSON, checked by a small validator
// ---------------------------------------------------------------------------
struct Validator
{
  const std::string& s;
  size_t             i = 0;

  void Space (void) { while (i < s.size () && strchr (" \t\r\n", s [i])) i++; }
  bool Eat (char c) { Space (); if (i < s.size () && s [i] == c) { i++; return true; } return false; }

  bool String (void)
  {
    if (! Eat ('"')) return false;
    for (; i < s.size (); i++)
    {
      const unsigned char c = static_cast <unsigned char> (s [i]);
      if (c == '"') { i++; return true; }
      if (c < 0x20) return false;
      if (c != '\\') continue;
      if (++i >= s.size ()) return false;
      if (s [i] == 'u') { for (int k = 0; k < 4; k++) if (++i >= s.size () || ! isxdigit (static_cast <unsigned char> (s [i]))) return false; }
      else if (! strchr ("\"\\/bfnrt", s [i])) return false;
    }
    return false;
  }

  bool Value (void)
  {
    Space ();
    if (i >= s.size ()) return false;
    if (s [i] == '"') return String ();
    if (s [i] == '{' || s [i] == '[')
    {
      const bool object = (s [i++] == '{');
      const char close  = object ? '}' : ']';
      if (Eat (close)) return true;
      do { if (object && (! (Space (), String ()) || ! Eat (':'))) return false; if (! Value ()) return false; } while (Eat (','));
      return Eat (close);
    }
    for (const char* w : { "true", "false", "null" })
      if (s.compare (i, strlen (w), w) == 0) { i += strlen (w); return true; }
    const size_t start = i;
    if (s [i] == '-') i++;
    while (i < s.size () && isdigit (static_cast <unsigned char> (s [i]))) i++;
    if (i == start || ! isdigit (static_cast <unsigned char> (s [i - 1]))) return false;
    if (i >= s.size () || s [i] != '.') return true;
    const size_t fraction = ++i;
    while (i < s.size () && isdigit (static_cast <unsigned char> (s [i]))) i++;
    return i > fraction;
  }

  bool All (void) { const bool ok = Value (); Space (); return ok && i == s.size (); }
};

static bool Valid (const std::string& s) { return Validator { s }.All (); }

static void TestJson (void)
{
  CHECK (Valid ("{\"a\": [1, -2, {\"b\": null}], \"c\": true}") && ! Valid ("{\"a\": }") && ! Valid ("[1,]") && ! Valid ("{} x") && ! Valid ("\"\n\""));

  CHECK (JsonString ("a\"b\\c") == "\"a\\\"b\\\\c\"");
  CHECK (JsonString ("\n\x01") == "\"\\u000a\\u0001\"");
  CHECK (JsonString ("\xC3\xA4\xE2\x82\xAC\xF0\x9F\x98\x80") == "\"\xC3\xA4\xE2\x82\xAC\xF0\x9F\x98\x80\"");
  CHECK (JsonString ("\xFF") == "\"\\ufffd\"" && JsonString ("\xC3") == "\"\\ufffd\"" && Has (JsonString ("\xED\xA0\x80"), "\\ufffd"));

  Run run;
  run.version = "1.2.3";
  CHECK (Valid (ToJson (run)));
  CHECK (Has (ToJson (run), "\"format\": 1") && Has (ToJson (run), "\"driver\": null") && Has (ToJson (run), "\"windows\": null") && Has (ToJson (run), "\"displays\": []"));

  run.error = "Not \"supported\"";
  CHECK (Valid (ToJson (run)) && Has (ToJson (run), "\"error\": \"Not \\\"supported\\\"\""));

  run.error.clear ();
  run.driver   = "621.35";
  run.windows  = "26200.1234";
  run.verified = true;

  Result ok, bad;
  ok.name      = "Display \"1\"";
  ok.device    = "\\\\.\\DISPLAY1";
  ok.report    = Parse (GoodAnswer ());
  ok.hasReport = true;
  bad.error    = "Rejected.";
  ok.gpu       = 0;
  run.gpus     = { Card ({ Offer (3, 2), Offer (3, 2) }), Card ({ Offer (1, 0, false, 1) }) };
  run.gpus [0].hasRegistry = run.gpus [0].registryRead = true;
  run.gpus [0].registry.control = 3; run.gpus [0].registry.userControl = 0xD;
  run.displays = { ok, bad };

  std::string s = ToJson (run);
  CHECK (Has (s, "\"windows\": \"26200.1234\""));
  CHECK (Valid (s) && Has (s, "\"available\": true") && Has (s, "\"planesInUse\": 2") && Has (s, "\"mpo\": null") && Has (s, "\"refusals\": []"));
  CHECK (Has (s, "\\\\\\\\.\\\\DISPLAY1") && Has (s, "\"empty\": true"));
  CHECK (Has (s, "\"mpoPlanes\": 4") && Has (s, "\"offersOverlap\": true") && Has (s, "\"hardwarePlanes\": 8") && Has (s, "\"withScalerAtLeast\": 4") && Has (s, "\"withoutScalerAtMost\": 4"));
  CHECK (Has (s, "\"mpoPlanes\": null") && Has (s, "\"hardwarePlanes\": null") && Has (s, "\"withScalerAtLeast\": null") && Has (s, "\"withoutScalerAtMost\": null"));
  CHECK (Has (s, "\"gpu\": 0") && Has (s, "\"gpu\": null"));
  CHECK (Has (s, "\"mpoControl\": 3") && Has (s, "\"mpoUserControl\": 13") && Has (s, "\"maxExposedPlanesPerSource\": null") && Has (s, "\"restartPending\": false") && Has (s, "\"registry\": null"));
  CHECK (Has (s, "\"likelyInEffect\": { \"mpoControl\": 3, \"mpoUserControl\": 13, \"maxExposedPlanesPerSource\": null }"));

  run.gpus [0].restartPending      = true;
  run.gpus [0].inEffect.control    = 2;
  run.gpus [0].inEffect.maxPlanes  = 4;
  s = ToJson (run);
  CHECK (Valid (s) && Has (s, "\"mpoControl\": 3") && Has (s, "\"restartPending\": true") &&
         Has (s, "\"likelyInEffect\": { \"mpoControl\": 2, \"mpoUserControl\": null, \"maxExposedPlanesPerSource\": 4 }"));

  run.displays [0].report.planes  = 1;
  run.displays [0].report.reasons = 0x280;
  run.displays [0].report.flip.clear ();
  s = ToJson (run);
  CHECK (Valid (s) && Has (s, "\"available\": false") && Has (s, "\"code\": 17") && Has (s, "\"code\": 19") && Has (s, "\"planes\": []"));
}

// ---------------------------------------------------------------------------
// What Windows reports
// ---------------------------------------------------------------------------
static WindowsMpo Reported (uint32_t planes, uint32_t rgb, uint32_t yuv, uint32_t caps)
{
  WindowsMpo w;
  w.known = true; w.planes = planes; w.rgb = rgb; w.yuv = yuv; w.caps = caps; w.stretch = 10.0f; w.shrink = 0.5f;
  return w;
}

static std::string Names (const WindowsMpo& w)
{
  std::string s;
  for (const char* name : CapNames (w)) { s += s.empty () ? "" : ","; s += name; }
  return s;
}

static void TestWindowsMpo (void)
{
  // dxdiag's line for an RTX 4090, except for HDR, which is not one of these capabilities
  CHECK (Names (Reported (3, 2, 2, 0x3F0)) == "RGB,YUV,BILINEAR,HIGH_FILTER,STRETCH_YUV,STRETCH_RGB,SHARED,IMMEDIATE");

  // The thresholds of DXGI differ
  CHECK (Names (Reported (3, 1, 1, 0x030)) == "YUV,STRETCH_YUV");
  CHECK (Names (Reported (3, 2, 0, 0x030)) == "RGB,STRETCH_RGB");
  CHECK (Names (Reported (3, 1, 0, 0x030)).empty () && Names (Reported (1, 0, 0, 0)).empty ());
  CHECK (Names (Reported (3, 2, 1, 0x000)) == "RGB,YUV");
  CHECK (Names (Reported (3, 0, 0, 0xC0F)) == "ROTATION,ROTATION_WITHOUT_INDEPENDENT_FLIP,VERTICAL_FLIP,HORIZONTAL_FLIP,PLANE0_FOR_VIRTUAL_MODE_ONLY,MPO3");

  // Compared with the driver
  const Report three = Offer (3, 2), one = Offer (1, 0, false, 8);
  std::string s = Summary (Reported (3, 2, 2, 0x3F0), &three, false);
  CHECK (Has (s, "reports 3 planes, scaled 0.500x to 10.000x") && Has (s, "    RGB, YUV, ") && ! Has (s, "driver") && ! Has (s, "Raw"));
  CHECK (! Has (Summary (Reported (3, 2, 2, 0), nullptr, false), "driver"));
  CHECK (Has (Summary (Reported (3, 0, 0, 0), nullptr, false), "No capabilities"));
  CHECK (Has (Summary (Reported (2, 2, 2, 0), &three, false), "not what the driver offers"));
  CHECK (Has (Summary (Reported (1, 0, 0, 0), &three, false), "turned off in Windows"));
  CHECK (Has (Summary (Reported (0, 0, 0, 0), &three, false), "turned off in Windows"));
  CHECK (Has (Summary (Reported (3, 2, 2, 0), &one,   false), "does not offer MPO"));
  s = Summary (Reported (1, 0, 0, 0), &one, false);
  CHECK (Has (s, "reports no MPO") && ! Has (s, "driver"));
  CHECK (! Has (Summary (Reported (0, 0, 0, 0), &one, false), "driver")); // 0 and 1 both mean none
  CHECK (Has (Summary (WindowsMpo { }, &three, true), "did not report") && ! Has (Summary (WindowsMpo { }, &three, true), "turned off"));

  // The counts are only explained if they are what is expected
  const Report unknown = Offer (3, 2, true, 8, false);
  CHECK (  Has (Summary (Reported (3, 2, 2, 0x100), &three,   true), "planes beyond the first"));
  CHECK (! Has (Summary (Reported (3, 3, 2, 0x100), &three,   true), "planes beyond the first"));
  CHECK (! Has (Summary (Reported (3, 2, 3, 0x100), &three,   true), "planes beyond the first"));
  CHECK (! Has (Summary (Reported (3, 2, 2, 0x000), &three,   true), "planes beyond the first"));
  CHECK (! Has (Summary (Reported (3, 0, 0, 0x100), &unknown, true), "planes beyond the first"));
  CHECK (Has (Summary (Reported (3, 2, 1, 0x100), nullptr, true), "3 planes, 2 RGB, 1 YUV, capabilities 0x00000100"));

  // Settings
  WindowsSettings set;
  CHECK (! set.MpoOff () && SettingsText (set, std::nullopt).empty () && SettingsText (set, 1).empty () && SettingsText (set, 2).empty ());
  CHECK (Has (SettingsText (set, 0), "displays are turned off"));
  set.disableOverlays = 0; set.overlayTestMode = 0;
  CHECK (! set.MpoOff () && SettingsText (set, 1).empty ());
  set.disableOverlays = 1;
  CHECK (set.MpoOff () && set.KernelOff () && ! set.DwmOff () && Has (SettingsText (set, 1), "DisableOverlays is 1") && ! Has (SettingsText (set, 1), "OverlayTestMode"));
  set.disableOverlays.reset ();
  set.overlayTestMode = 5;
  CHECK (set.DwmOff () && set.MpoOff () && ! set.KernelOff () && Has (SettingsText (set, 1), "turned off in Windows") && ! Has (SettingsText (set, 1), "tints"));

  // It is a level, and not a set of bits
  for (uint32_t v : { 1u, 2u, 3u, 4u, 6u, 7u, 0x15u, 0xFFFFFFFFu })
  {
    set.overlayTestMode = v;
    s = SettingsText (set, 1);
    CHECK (! set.DwmOff () && ! set.MpoOff () && Has (s, "does not turn off MPO") && Has (s, "tints") && Has (s, "driver's checks") == (v >= 4));
  }

  CHECK (! ReadDword (HKEY_CURRENT_USER, L"Software\\NvMpoTests_DoesNotExist", L"x"));
  CHECK (! QueryWindowsMpo (0, 0).known);
  const auto power = DisplayPowerState ();
  CHECK (! power || *power <= 2);

  // JSON
  Run run;
  CHECK (Has (ToJson (run), "\"windowsSettings\": null") && Has (ToJson (run), "\"displaysOff\": null"));

  Result res;
  res.windows      = Reported (3, 2, 2, 0x110);
  run.displays     = { res, Result { } };
  run.hasSettings  = true;
  run.settings     = { std::nullopt, 5 };
  run.displayPower = 0;
  s = ToJson (run);
  CHECK (Valid (s) && Has (s, "\"windowsSettings\": { \"disableOverlays\": null, \"overlayTestMode\": 5, \"mpoTurnedOff\": true }") && Has (s, "\"displaysOff\": true"));
  CHECK (Has (s, "\"windowsMpo\": { \"maxPlanes\": 3, \"maxRgbPlanes\": 2, \"maxYuvPlanes\": 2, \"maxStretch\": 10.000, \"maxShrink\": 0.500, "
                 "\"capabilityBits\": 272, \"capabilities\": [\"RGB\", \"YUV\", \"STRETCH_RGB\", \"SHARED\"] }") && Has (s, "\"windowsMpo\": null"));

  run.displays [0].windows.stretch = INFINITY;
  run.displays [0].windows.rgb = run.displays [0].windows.yuv = run.displays [0].windows.caps = 0;
  run.displayPower = 2;
  s = ToJson (run);
  CHECK (Valid (s) && Has (s, "\"maxStretch\": null") && Has (s, "\"capabilities\": []") && Has (s, "\"displaysOff\": false"));
}

// ---------------------------------------------------------------------------
// Changes between two runs
// ---------------------------------------------------------------------------
static Run Watched (void)
{
  Result d;
  d.name      = "LG";
  d.device    = "D1";
  d.monitor   = "GSM";
  d.width     = 3840; d.height = 2160; d.refresh = 120;
  d.report    = Parse (GoodAnswer ());
  d.hasReport = true;
  d.windows   = Reported (3, 2, 2, 0x3F0);
  d.gpu       = 0;

  Run run;
  run.gpus            = { Card ({ Offer (3, 2), Offer (3, 2) }) };
  run.gpus [0].adapterId = 7;
  run.gpus [0].hasRegistry = run.gpus [0].registryRead = true;
  run.displays        = { d };
  run.hasSettings     = true;
  run.displayPower    = 1;
  return run;
}

static void TestLive (void)
{
  Run  run  = Watched ();
  auto Text = [](const Run& r) { std::string s; for (const auto& l : live::View (r, "Title")) s += l + "\n"; return s; };

  std::string s = Text (run);
  CHECK (s.compare (0, 6, "Title\n") == 0 && Has (s, "\nLG (D1), 3840 x 2160 @ 120 Hz: 2 of 3 planes in use\n    Plane 0: ") && Has (s, "    Plane 1: "));
  CHECK (Has (s, "planes assigned for MPO to 2 displays, 2 in use\n"));

  // Scaled, evenly and not
  auto& flip = run.displays [0].report.flip;
  for (int k = 1; k < 9; k++) flip [0].v [k] = 0;
  flip [0].v [3] = 1920; flip [0].v [4] = 1080; flip [0].v [7] = 1920; flip [0].v [8] = 1080;
  CHECK (Has (Text (run), "Plane 0: 1920 x 1080 at (0, 0)\n"));
  flip [0].v [7] = 3840; flip [0].v [8] = 2160;
  CHECK (Has (Text (run), "1920 x 1080 at (0, 0), scaled to 3840 x 2160 (2.00x)\n"));
  flip [0].v [8] = 1080;
  CHECK (Has (Text (run), "scaled to 3840 x 1080 (2.00x by 1.00x)\n"));
  flip [0].v [3] = 0;
  CHECK (Has (Text (run), "0 x 1080 at (0, 0), scaled to 3840 x 1080\n"));

  // Planes that are gone
  flip [1].empty = true;
  CHECK (! Has (Text (run), "Plane 1"));

  // Refused, not answered, and not asked
  run.displays [0].report.planes  = 1;
  run.displays [0].report.reasons = 0x80;
  s = Text (run);
  CHECK (Has (s, "MPO is unavailable") && ! Has (s, "of 1 planes") && Has (s, ", 0 in use"));
  run.displays [0].hasReport = false;
  run.displays [0].error     = "No answer.";
  run.error                  = "Not asked.";
  run.displayPower           = 0;
  s = Text (run);
  CHECK (Has (s, "  No answer.\n") && Has (s, "\nNot asked.\n") && Has (s, "turned off to save power"));

  // Lines are cut by character, and cannot control the console
  CHECK (live::Cut ("abc", 2) == "ab" && live::Cut ("abc", 3) == "abc" && live::Cut ("a\x1b[2J\n", 9) == "a?[2J?");
  CHECK (live::Cut ("\xC3\xA4\xC3\xB6z", 2) == "\xC3\xA4\xC3\xB6");

  CHECK (live::Frame ({ "a", "b" }, 80, 3) == "\x1b[H\x1b[Ka\r\n\x1b[Kb\r\n\x1b[J");
  CHECK (live::Frame ({ "a", "b" }, 80, 2) == "\x1b[H\x1b[Ka\r\n\x1b[Kb"); // Must not scroll
  CHECK (live::Frame ({ "a", "b", "c" }, 5, 2) == "\x1b[H\x1b[Ka\r\n\x1b[K... 2");
  CHECK (live::Frame ({ "a", "b" }, 5, 1) == "\x1b[H\x1b[K... 2");
  CHECK (live::Frame ({ "a" }, 0, 0) == "\x1b[H");
}

static void TestProcesses (void)
{
  typedef processes::Rect Rect;
  const Rect     a = { 0, 0, 3840, 2160 }, b = { 141, 1180, 1344, 1946 };
  const uint64_t sec = 10000000;

  processes::Tracker t;
  CHECK (t.Owner (1, 0, a).empty ());

  // Planes of DWM
  t.OnProcessFlip (1, 0, "dwm.exe (1)", sec);
  CHECK (t.Owner (1, 0, a).empty ());                 // Not known to be shown there
  t.OnShown (1, 0, a, sec + 1);
  CHECK (t.Owner (1, 0, a) == "dwm.exe (1)");
  CHECK (t.Owner (0, 0, a).empty () && t.Owner (1, 1, a).empty () && t.Owner (1, 0, b).empty ());

  // Surfaces, which may only be presented to later on
  t.OnSurfaceFlip (1, 1, 77, 2 * sec);
  t.OnShown       (1, 1, b, 2 * sec);
  CHECK (t.Owner (1, 1, b).empty ());
  t.OnPresent (77, "game.exe (2)");
  t.OnPresent (78, "other.exe (3)");
  CHECK (t.Owner (1, 1, b) == "game.exe (2)" && t.Owner (1, 0, a) == "dwm.exe (1)");

  // Not presented for long, and shown by something else
  t.OnShown (1, 1, b, 3 * sec);
  CHECK (t.Owner (1, 1, b) == "game.exe (2)");
  t.OnShown (1, 1, b, 3 * sec + 1);
  CHECK (t.Owner (1, 1, b).empty ());

  // Back to DWM, then to another surface
  t.OnProcessFlip (1, 1, "dwm.exe (1)", 4 * sec);
  t.OnShown       (1, 1, b, 4 * sec);
  CHECK (t.Owner (1, 1, b) == "dwm.exe (1)");
  t.OnSurfaceFlip (1, 1, 78, 5 * sec);
  t.OnShown       (1, 1, b, 5 * sec);
  CHECK (t.Owner (1, 1, b) == "other.exe (3)");
  t.OnDisabled    (1, 1);
  CHECK (t.Owner (1, 1, b).empty ());

  // Too many surfaces are forgotten, and come back
  t.OnSurfaceFlip (1, 1, 78, 6 * sec);
  t.OnShown       (1, 1, b, 6 * sec);
  for (uint64_t i = 0; i < 5000; i++) t.OnPresent (1000 + i, "x");
  CHECK (t.Owner (1, 1, b).empty ());
  t.OnPresent (78, "other.exe (3)");
  CHECK (t.Owner (1, 1, b) == "other.exe (3)");

  // In the views
  const Run was = Watched ();
  Run       now = was;
  now.displays [0].source = 4;
  auto& flip = now.displays [0].report.flip;
  t.OnProcessFlip (4, 0, "dwm.exe (1)", sec);
  t.OnShown       (4, 0, { flip [0].v [5], flip [0].v [6], flip [0].v [7], flip [0].v [8] }, sec);
  processes::Annotate (now, t);
  CHECK (flip [0].owner == "dwm.exe (1)" && flip [1].owner.empty ());
  CHECK (Has (live::PlaneText (flip [0]), "), dwm.exe (1)") && ! Has (live::PlaneText (flip [1]), "), "));
  CHECK (Has (Summary (now.displays [0].report), ", dwm.exe (1)\n"));

  CHECK (Has (watch::Changes (was, now), ": processes identified\n"));
  CHECK (watch::Changes (now, now).empty () && watch::Changes (now, was).empty ()); // Only no longer known
  flip [0].empty = true;
  processes::Annotate (now, t);
  CHECK (flip [0].owner.empty ());
  CHECK (live::View (now, "T", "Note") [1] == "Note");

  // Planes from events, if the driver does not answer
  t.Forget ();
  t.OnPresent (77, "game.exe (2)");
  t.OnProcessFlip (4, 0, "dwm.exe (1)", sec);
  t.OnShown       (4, 0, a, sec, a);
  t.OnSurfaceFlip (4, 1, 77, sec);
  t.OnShown       (4, 1, { 300, 300, 1580, 1020 }, sec, { 0, 0, 640, 360 });
  t.OnSurfaceFlip (4, 2, 77, sec);                    // Not known to be shown
  t.OnShown       (4, 3, { 5, 5, 5, 5 }, sec);        // Nothing to see
  t.OnShown       (3, 0, a, sec, a);                  // Another display
  CHECK (t.Seen (4).size () == 2 && t.Seen (3).size () == 1 && t.Seen (2).empty ());

  processes::Annotate (now, t);
  CHECK (! now.displays [0].hasEvents && now.displays [0].events.empty ());

  now = was;
  now.displays [0].source    = 4;
  now.displays [0].hasReport = false;
  now.displays [0].error     = "No.";
  Run none = now;
  none.displays [0].gpu = -1;
  processes::Annotate (none, t);
  CHECK (! none.displays [0].hasEvents);
  CHECK (! Has (live::View (none, "T") [1], "events"));

  none = now;
  processes::Annotate (none, processes::Tracker ());
  processes::Annotate (now,  t);
  std::string s;
  for (const auto& l : live::View (now, "T")) s += l + "\n";
  CHECK (Has (s, "T\nPlanes that are seen come from events") && Has (s, "@ 120 Hz: 2 planes seen, Windows offers 3\n  No.\n    Plane 0: 3840 x 2160 at (0, 0), dwm.exe (1)\n"
                 "    Plane 1: 640 x 360 at (300, 300), scaled to 1280 x 720 (2.00x), game.exe (2)\n"));

  // What Windows offers
  auto Line = [](const Run& r) { for (const auto& l : live::View (r, "T")) if (Has (l, "LG (D1)")) return l; return std::string (); };
  CHECK (Has (Line (none), "Hz: 0 planes seen, Windows offers 3"));
  Run other = now;
  other.displays [0].windows.planes = 1;
  CHECK (Has (Line (other), "Hz: 2 planes seen, Windows offers no MPO"));
  other.displays [0].events.clear ();
  CHECK (Has (Line (other), "Hz: Windows offers no MPO"));
  CHECK (live::View (other, "T") [1].empty ()); // No note about planes
  other.displays [0].windows.known = false;
  CHECK (Has (Line (other), "Hz: 0 planes seen") && ! Has (Line (other), "Windows"));
  other = now;
  other.displays [0].hasEvents = false;
  CHECK (Has (Line (other), "Hz: Windows offers 3"));

  s = watch::Changes (none, now);
  CHECK (Has (s, ": 2 planes seen (was 0)\n    Plane 0: ") && Has (s, "game.exe (2)\n"));
  CHECK (watch::Changes (now, now).empty ());
  Run moved = now;
  moved.displays [0].events [1].v [5]++;
  CHECK (Has (watch::Changes (now, moved), ": planes moved or resized\n"));
  moved = now;
  moved.displays [0].events [1].slot = 2;
  CHECK (Has (watch::Changes (now, moved), ": now on another plane\n"));
  moved = now;
  moved.displays [0].events [1].owner = "other.exe (3)";
  CHECK (Has (watch::Changes (now, moved), ": processes identified\n"));
  CHECK (Has (watch::Changes (was, now), "the driver does not answer"));

  t.OnDisabled (4, 1);
  CHECK (t.Seen (4).size () == 1);
  t.Forget ();
  CHECK (t.Seen (4).empty ());

  // What makes planes be forgotten
  CHECK (processes::Layout (was) == processes::Layout (was));
  moved = was; moved.displays [0].width++;       CHECK (processes::Layout (was) != processes::Layout (moved));
  moved = was; moved.displays [0].source++;      CHECK (processes::Layout (was) != processes::Layout (moved));
  moved = was; moved.gpus [0].adapterId++;       CHECK (processes::Layout (was) != processes::Layout (moved));
  moved = was; moved.displayPower = 0;           CHECK (processes::Layout (was) != processes::Layout (moved));
}

static void TestWatch (void)
{
  const Run was = Watched ();
  Run       now = was;
  CHECK (watch::Changes (was, now).empty ());

  // Of the same flip, only what is shown matters
  Buffer b = GoodAnswer ();
  Put <int32_t> (b, 0xA74F + 2 * 0x34, 5);                  // Id of an empty plane
  Put <int32_t> (b, 0xA74F + 1 * 0x34, 4);                  // Id of a plane
  Put <int32_t> (b, 0xA74F + 1 * 0x34 + 4 + 2 * 16, 1);     // Third rectangle
  now.displays [0].report = Parse (b);
  CHECK (watch::Changes (was, now).empty ());

  // Destination
  b = GoodAnswer ();
  Put <int32_t> (b, 0xA74F + 1 * 0x34 + 4 + 1 * 16, 100);
  now.displays [0].report = Parse (b);
  std::string s = watch::Changes (was, now);
  CHECK (Has (s, "LG (D1): planes moved or resized\n") && Has (s, "shown at (100, 190)"));

  // The same on another plane, and on several others
  now.displays [0].report = was.displays [0].report;
  for (auto& p : now.displays [0].report.flip) if (! p.empty && p.slot == 1) p.slot = 2;
  s = watch::Changes (was, now);
  CHECK (Has (s, "LG (D1): now on another plane") && Has (s, "Plane 2: ") && ! Has (s, "moved"));
  for (auto& p : now.displays [0].report.flip) if (! p.empty && p.slot == 0) p.slot = 1;
  s = watch::Changes (was, now);
  CHECK (Has (s, "LG (D1): now on other planes") && ! Has (s, "moved"));

  // Moved as well
  now.displays [0].report = was.displays [0].report;
  for (auto& p : now.displays [0].report.flip) if (! p.empty && p.slot == 1) { p.slot = 2; p.v [5] += 10; }
  s = watch::Changes (was, now);
  CHECK (Has (s, "planes moved or resized") && ! Has (s, "now on"));

  // An additional plane
  b = GoodAnswer ();
  PutPlane (b, 2, 2, 0, 0, 10, 10);
  now.displays [0].report = Parse (b);
  s = watch::Changes (was, now);
  CHECK (Has (s, "LG (D1): 3 in use (was 2)\n") && Has (s, "Plane 2: 10 x 10") && ! Has (s, "moved") && ! Has (s, "offered (was"));

  // MPO is lost, and regained
  now.displays [0].report = was.displays [0].report;
  now.displays [0].report.planes  = 1;
  now.displays [0].report.visible = 1;
  now.displays [0].report.reasons = 0x80;
  s = watch::Changes (was, now);
  CHECK (Has (s, "1 plane offered (was 3), 1 in use (was 2)") && Has (s, "group of outputs"));
  s = watch::Changes (now, was);
  CHECK (Has (s, "3 planes offered (was 1), 2 in use (was 1)") && Has (s, "MPO is available"));

  // Without MPO, only the reason matters
  Run other = now;
  other.displays [0].report.visible = 4;
  other.displays [0].report.flip.clear ();
  CHECK (watch::Changes (now, other).empty ());
  other.displays [0].report.reasons = 0x200;
  s = watch::Changes (now, other);
  CHECK (Has (s, "another reason") && Has (s, "code 0x13") && ! Has (s, "in use (was"));

  // Errors
  now = was;
  now.displays [0].hasReport = false;
  now.displays [0].error     = "Rejected.";
  s = watch::Changes (was, now);
  CHECK (Has (s, "LG (D1): the driver does not answer\n  Rejected.\n"));
  CHECK (watch::Changes (now, now).empty ());
  other = now;
  other.displays [0].error = "Else.";
  CHECK (Has (watch::Changes (now, other), "Else."));
  s = watch::Changes (now, was);
  CHECK (Has (s, "the driver answers\n") && Has (s, "MPO is available"));

  // Modes, displays and what Windows reports
  now = was;
  now.displays [0].refresh = 144;
  CHECK (watch::Changes (was, now) == "LG (D1): now at 3840 x 2160 @ 144 Hz\n");
  now = was;
  now.displays [0].windows = Reported (1, 0, 0, 0);
  s = watch::Changes (was, now);
  CHECK (Has (s, "Windows reports something else") && Has (s, "no MPO") && Has (s, "0 RGB") && Has (s, "turned off in Windows"));
  now = was;
  now.displays [0].windows.rgb = 1;
  CHECK (Has (watch::Changes (was, now), "1 RGB, 2 YUV"));
  now = was;
  now.displays.clear ();
  CHECK (watch::Changes (was, now) == "LG (D1): no longer active\n");
  s = watch::Changes (now, was);
  CHECK (Has (s, "LG (D1): active at 3840 x 2160 @ 120 Hz\n") && Has (s, "MPO is available") && Has (s, "Windows reports 3 planes"));
  now = was;
  now.displays [0].monitor = "ASR"; // Another display got the name
  CHECK (Has (watch::Changes (was, now), "active at"));

  // Graphics cards
  now = was;
  now.gpus [0] = Card ({ Offer (3, 4), Offer (3, 4) });
  now.gpus [0].adapterId = 7; now.gpus [0].hasRegistry = now.gpus [0].registryRead = true;
  CHECK (watch::Changes (was, now) == "Card: 6 planes assigned for MPO (was 4), to 2 displays, 6 offered in total\n");
  now.gpus [0] = Card ({ Offer (3, 2) });
  now.gpus [0].adapterId = 7; now.gpus [0].hasRegistry = now.gpus [0].registryRead = true;
  CHECK (Has (watch::Changes (was, now), "3 planes assigned for MPO (was 4), to 1 display, 3 offered"));
  now.gpus [0] = Card ({ Offer (1, 0, false), Offer (1, 0, false) });
  now.gpus [0].adapterId = 7; now.gpus [0].hasRegistry = now.gpus [0].registryRead = true;
  CHECK (Has (watch::Changes (was, now), "Card: no planes assigned for MPO"));
  CHECK (Has (watch::Changes (now, was), "Card: 4 planes assigned for MPO, to 2 displays"));
  now = was;
  now.gpus [0].complete = false;
  CHECK (Has (watch::Changes (was, now), "are unknown"));
  now = was;
  now.gpus [0].adapterId = 8;
  s = watch::Changes (was, now);
  CHECK (Has (s, "Card: the driver was started\n") && Has (s, "4 planes assigned"));
  now = was;
  now.gpus [0].registry.control = 3;
  now.gpus [0].restartPending   = true;
  CHECK (Has (watch::Changes (was, now), "must be restarted"));

  // Windows
  now = was;
  now.displayPower = 0;
  CHECK (watch::Changes (was, now) == "The displays were turned off to save power\n" && watch::Changes (now, was) == "The displays were turned on\n");
  other = was;
  other.displayPower = 2;
  CHECK (watch::Changes (was, other).empty () && watch::Changes (other, was).empty ());
  other.displayPower.reset ();
  CHECK (watch::Changes (was, other).empty ());
  now = was;
  now.settings.overlayTestMode = 5;
  CHECK (Has (watch::Changes (was, now), "applied after a restart") && Has (watch::Changes (was, now), "OverlayTestMode is 5"));
  now = was;
  now.error = "Nothing.";
  CHECK (watch::Changes (was, now) == "Nothing.\n" && watch::Changes (now, now).empty ());
}

// ---------------------------------------------------------------------------
// Monitors
// ---------------------------------------------------------------------------
static void TestMonitor (void)
{
  const auto id = monitor::ParseId (L"GSM84CD");
  CHECK (id && *id == (monitor::Id { 0x1E, 0x6D, 0xCD, 0x84 }));
  CHECK (monitor::ParseId (L"gsm84cd") == id);
  for (const wchar_t* bad : { L"", L"GSM84C", L"GSM84CD1", L"GS184CD", L"GSM84CG", L"GSM 4CD" }) CHECK (! monitor::ParseId (bad));

  CHECK (monitor::DeviceKey (L"\\\\?\\DISPLAY#GSM84CD#5&32de&2&UID4352#{e6f0}") ==
         L"SYSTEM\\CurrentControlSet\\Enum\\DISPLAY\\GSM84CD\\5&32de&2&UID4352\\Device Parameters");
  for (const wchar_t* bad : { L"", L"\\\\?\\DISPLAY#", L"\\\\?\\DISPLAY#A", L"\\\\?\\DISPLAY#A#B", L"\\\\?\\DISPLAY##B#C", L"\\\\?\\DISPLAY#A##C",
                              L"\\\\?\\PCI#A#B#C", L"\\\\?\\DISPLAY#..\\A#B#C", L"\\\\?\\DISPLAY#A#..\\B#C" }) CHECK (monitor::DeviceKey (bad).empty ());
  CHECK (! monitor::HasWindowsOverride (L"\\\\?\\DISPLAY#NVM0000#x#y") && ! monitor::HasWindowsOverride (L""));
  CHECK (monitor::FastestMode (L"nothing").Rate () == 0);

  // Overrides of the driver
  const std::wstring root = L"Software\\NvMpoTests_M" + std::to_wstring (GetCurrentProcessId ());
  HKEY hKey = nullptr;
  CHECK (RegCreateKeyExW (HKEY_CURRENT_USER, root.c_str (), 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &hKey, nullptr) == ERROR_SUCCESS);
  if (! hKey) return;

  const BYTE data [] = { 0x1E, 0x6D, 0xCD, 0x84, 0, 0 }, other [] = { 0x1E, 0x6D, 0xCD, 0x85, 0, 0 };
  const std::vector <BYTE> big (10000, 0x1E);
  CHECK (! monitor::HasDriverOverride (hKey, *id));
  RegSetValueExW (hKey, L"A",                  0, REG_BINARY, data,  sizeof (data));
  RegSetValueExW (hKey, L"Big",                0, REG_BINARY, big.data (), static_cast <DWORD> (big.size ()));
  RegSetValueExW (hKey, L"OverrideEdidFlags0", 0, REG_BINARY, other, sizeof (other));
  RegSetValueExW (hKey, L"OverrideEdidFlags1", 0, REG_BINARY, data,  3);
  RegSetValueExW (hKey, L"OverrideEdidFlags2", 0, REG_DWORD,  data,  4);
  CHECK (! monitor::HasDriverOverride (hKey, *id));
  RegSetValueExW (hKey, L"OverrideEdidFlags3", 0, REG_BINARY, data,  sizeof (data));
  CHECK (monitor::HasDriverOverride (hKey, *id));
  RegCloseKey (hKey);
  RegDeleteTreeW (HKEY_CURRENT_USER, root.c_str ());

  // Text
  Report r = Offer (1, 0, false);
  r.reasons = kReasonGroup;
  monitor::Details d;
  CHECK (monitor::Summary (d, { 3840, 2160, 120 }, &r).empty ());
  d.fastest = { 3840, 2160, 165 };
  CHECK (Has (monitor::Summary (d, { 3840, 2160, 120 }, &r), "3840 x 2160 @ 165 Hz, which may need several outputs"));
  CHECK (Has (monitor::Summary (d, { 3840, 2160, 165 }, &r), "which is in use"));
  CHECK (monitor::Summary (d, { 3840, 2160, 120 }, nullptr).empty ());
  r.reasons = 0x40;
  CHECK (monitor::Summary (d, { 3840, 2160, 120 }, &r).empty ());
  r.reasons = kReasonGroup; r.planes = 3;
  CHECK (monitor::Summary (d, { 3840, 2160, 120 }, &r).empty ());
  d.driverOverride = true;
  std::string s = monitor::Summary (d, { }, nullptr);
  CHECK (Has (s, "OverrideEdidFlags") && ! Has (s, "EDID_OVERRIDE") && Has (s, "Remove this before"));
  d.driverOverride = false; d.windowsOverride = true;
  s = monitor::Summary (d, { }, nullptr);
  CHECK (! Has (s, "OverrideEdidFlags") && Has (s, "EDID_OVERRIDE"));

  Run run;
  Result res;
  run.displays = { res };
  CHECK (Has (ToJson (run), "\"fastestMode\": null") && Has (ToJson (run), "\"edidOverrides\": { \"driver\": false, \"windows\": false }"));
  run.displays [0].details = d;
  s = ToJson (run);
  CHECK (Valid (s) && Has (s, "\"fastestMode\": { \"width\": 3840, \"height\": 2160, \"refresh\": 165 }") && Has (s, "\"windows\": true }"));

  Run was = Watched (), now = was;
  now.displays [0].details.driverOverride = true;
  CHECK (Has (watch::Changes (was, now), "EDID overrides changed"));
}

// ---------------------------------------------------------------------------
// Report files
// ---------------------------------------------------------------------------
static void TestReportFile (void)
{
  const Buffer          b = GoodAnswer ();
  Buffer                c (NV_MPO_DIAG_SIZE, 0);
  c.front () = 1; c.back () = 0xFE;
  std::vector <Buffer>  out;

  const std::string one = reportfile::FromAnswer ("D1", b), two = reportfile::FromAnswer ("D2", c);
  std::string       all = std::string (reportfile::kHeader) + "\n\nText\n00000 zz\n\n--- JSON ---\n{\n}\n" + one + two;

  CHECK (reportfile::IsReport (all) && ! reportfile::IsReport (one) && ! reportfile::IsReport (""));
  CHECK (one.size () < 4000);
  CHECK (reportfile::ToAnswers (all, out) && out.size () == 2 && out [0] == b && out [1] == c);

  // Files can be changed on their way
  std::string crlf;
  for (char ch : all) { if (ch == '\n') crlf += '\r'; crlf += ch; }
  out.clear ();
  CHECK (reportfile::ToAnswers (crlf, out) && out.size () == 2 && out [0] == b && out [1] == c);
  out.clear ();
  CHECK (reportfile::ToAnswers (all.substr (0, all.size () - 1), out) && out.size () == 2 && out [1] == c);
  out.clear ();
  CHECK (reportfile::ToAnswers ("", out) && out.empty ());

  const std::string head = std::string (reportfile::kAnswer) + std::to_string (NV_MPO_DIAG_SIZE) + " D ---\n";
  auto Accepted = [&](const std::string& rows) { out.clear (); return reportfile::ToAnswers (head + rows, out); };
  CHECK (Accepted ("") && out.size () == 1);
  CHECK (Accepted ("00000 01\n") && out [0][0] == 1);
  CHECK (Accepted ("0AAAE ff\n") && out [0].back () == 0xFF);
  for (const char* bad : { "0AAAE FF00\n", "0AAAF 00\n", "FFFFFFFF 00\n", "FFFFFFFFF 00\n", "00000\n", "00000 \n", "00000 0\n", "00000 0G\n", "0000G 00\n", "-1 00\n", " 00\n",
                           "00000 000000000000000000000000000000000000\n", "text\n" }) CHECK (! Accepted (bad));
  out.clear ();
  CHECK (! reportfile::ToAnswers (std::string (reportfile::kAnswer) + "4294967295 D ---\n", out));
  std::string many;
  for (size_t i = 0; i <= reportfile::kMaxAnswers; i++) many += head;
  out.clear ();
  CHECK (! reportfile::ToAnswers (many, out));
}

// ---------------------------------------------------------------------------
// Backups
// ---------------------------------------------------------------------------
static void TestBackup (void)
{
  CHECK (mpo::BackupPath (L"PCI\\VEN_10DE&DEV_2684\\4&1") == L"SOFTWARE\\NvMpoConfig.Backup\\PCI#VEN_10DE&DEV_2684#4&1");

  const std::wstring root = L"Software\\NvMpoTests_B" + std::to_wstring (GetCurrentProcessId ()), path = root + L"\\X";
  const HKEY         cu   = HKEY_CURRENT_USER;
  mpo::Values        a, b, v;
  a.control = 2; a.maxPlanes = 4;
  b.control = 3; b.userControl = 0xD;

  CHECK (! mpo::ReadBackup (cu, path, v) && mpo::DeleteBackup (cu, path) == ERROR_SUCCESS);
  CHECK (mpo::KeepBackup (cu, path, a) == ERROR_SUCCESS && mpo::ReadBackup (cu, path, v) && v == a);
  CHECK (mpo::KeepBackup (cu, path, b) == ERROR_SUCCESS && mpo::ReadBackup (cu, path, v) && v == a); // Only the first one is kept

  // One that was not completed does not count, and is replaced
  HKEY hKey = nullptr;
  CHECK (RegOpenKeyExW (cu, path.c_str (), 0, KEY_SET_VALUE, &hKey) == ERROR_SUCCESS);
  if (hKey) { RegDeleteValueW (hKey, mpo::kComplete); RegCloseKey (hKey); }
  CHECK (! mpo::ReadBackup (cu, path, v));
  CHECK (mpo::KeepBackup (cu, path, b) == ERROR_SUCCESS && mpo::ReadBackup (cu, path, v) && v == b);

  // That there were no values is worth keeping as well
  CHECK (mpo::DeleteBackup (cu, path) == ERROR_SUCCESS && ! mpo::ReadBackup (cu, path, v));
  CHECK (mpo::KeepBackup (cu, path, mpo::Values { }) == ERROR_SUCCESS);
  v = b;
  CHECK (mpo::ReadBackup (cu, path, v) && v == mpo::Values { });
  CHECK (RegDeleteTreeW (cu, root.c_str ()) == ERROR_SUCCESS);
}

// ---------------------------------------------------------------------------
// Driver files, using made up ones
// ---------------------------------------------------------------------------
static const driver::Expectation kWant = { NV_ESC_MPO_DIAG, NV_MPO_DIAG_SIZE, NV_MPO_DIAG_VER };

constexpr size_t kTable = 0x1200, kCodeRva = 0x1000, kCodeOff = 0x1000; // The second of three entries holds the command

static void PutEntry (Buffer& b, size_t off, uint32_t command, uint32_t size, uint32_t type, uint32_t admin, uint64_t function)
{
  Put <uint32_t> (b, off, command);
  Put <uint64_t> (b, off + 0x08, size);
  Put <uint32_t> (b, off + 0x10, type);
  Put <uint32_t> (b, off + 0x14, admin);
  Put <uint64_t> (b, off + 0x28, function);
}

static Buffer DriverImage (void)
{
  Buffer b (0x3000, 0);
  Put <uint16_t> (b, 0, IMAGE_DOS_SIGNATURE);
  Put <int32_t>  (b, 0x3C, 0x80);

  IMAGE_NT_HEADERS64 nt = { };
  nt.Signature                           = IMAGE_NT_SIGNATURE;
  nt.FileHeader.Machine                  = IMAGE_FILE_MACHINE_AMD64;
  nt.FileHeader.NumberOfSections         = 2;
  nt.FileHeader.SizeOfOptionalHeader     = sizeof (nt.OptionalHeader);
  nt.OptionalHeader.Magic                = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
  nt.OptionalHeader.ImageBase            = 0x140000000;
  nt.OptionalHeader.SizeOfImage          = 0x10000;
  Put (b, 0x80, nt);

  IMAGE_SECTION_HEADER code = { }, data = { };
  code.VirtualAddress = kCodeRva; code.SizeOfRawData = 0x200;  code.PointerToRawData = kCodeOff; code.Characteristics = IMAGE_SCN_MEM_EXECUTE;
  data.VirtualAddress = 0x5000;   data.SizeOfRawData = 0x1000; data.PointerToRawData = 0x1200;
  Put (b, 0x80 + sizeof (nt), code);
  Put (b, 0x80 + sizeof (nt) + sizeof (code), data);

  const uint8_t cmp [] = { 0x83, 0x7B, 0x30, 0x05 }; // cmp dword ptr [rbx+30h], 5
  memcpy (b.data () + kCodeOff + 0x19, cmp, sizeof (cmp));

  const uint64_t function = 0x140000000ull + kCodeRva;
  PutEntry (b, kTable,        0x06000012, 0x6F4,  0x103, 0, function);
  PutEntry (b, kTable + 0x38, 0x06000013, 0xAAAF, 3,     1, function);
  PutEntry (b, kTable + 0x70, 0xFFFFFFFF, 0,      0x10,  0, function);
  return b;
}

static std::wstring TempFile (void)
{
  wchar_t dir [MAX_PATH] = { }, path [MAX_PATH] = { };
  GetTempPathW (MAX_PATH, dir);
  GetTempFileNameW (dir, L"nvm", 0, path);
  return path;
}

static bool Accepts (const Buffer& b, std::string* reason = nullptr)
{
  const std::wstring path = TempFile ();
  FILE* f = nullptr;
  if (_wfopen_s (&f, path.c_str (), L"wb") != 0 || ! f) { printf ("Could not write a temporary file\n"); g_failures++; return false; }
  fwrite (b.data (), 1, b.size (), f);
  fclose (f);

  std::string   why;
  driver::Image image;
  const bool    ok = image.Load (path, why) && image.Supports (kWant, why);
  DeleteFileW (path.c_str ());
  if (reason) *reason = why;
  return ok;
}

template <typename T> static bool AcceptsAltered (size_t off, T v)
{
  Buffer b = DriverImage ();
  Put (b, off, v);
  return Accepts (b);
}

static void TestDriverFile (void)
{
  constexpr size_t entry = kTable + 0x38;
  std::string why;

  CHECK (Accepts (DriverImage (), &why));
  if (! why.empty ()) printf ("  (%s)\n", why.c_str ());

  CHECK (! AcceptsAltered <uint32_t> (entry,        0x06000015)); // Other command
  CHECK (! AcceptsAltered <uint32_t> (entry + 0x08, 0xAAB0));     // Other size
  CHECK (! AcceptsAltered <uint32_t> (entry + 0x10, 0x103));      // Allows larger packets
  CHECK (! AcceptsAltered <uint32_t> (entry + 0x14, 0));          // Not for administrators only
  CHECK (! AcceptsAltered <uint32_t> (entry + 0x18, 1));          // Other flags
  CHECK (! AcceptsAltered <uint32_t> (entry + 0x1C, 1));
  CHECK (! AcceptsAltered <uint8_t>  (kCodeOff + 0x1C, 6));       // Other version
  CHECK (! AcceptsAltered <uint8_t>  (kCodeOff + 0x1B, 0x34));    // Compares another field
  CHECK (! AcceptsAltered <uint32_t> (kTable, 0x07000012));       // Previous entry is of another group
  CHECK (! AcceptsAltered <uint32_t> (kTable, 0x06000014));       // Previous entry is out of order
  CHECK (! AcceptsAltered <uint32_t> (kTable + 0x70, 0x06000001));
  CHECK (! AcceptsAltered <uint32_t> (kTable + 0x70, 0x07000014));
  CHECK (  AcceptsAltered <uint32_t> (kTable + 0x70, 0x06000014));
  CHECK (! AcceptsAltered <uint64_t> (entry + 0x28, 0));                  // No function
  CHECK (! AcceptsAltered <uint64_t> (entry + 0x28, 0x150000000ull));     // Function is outside of the image
  CHECK (! AcceptsAltered <uint64_t> (entry + 0x28, 0xFFFFFFFFFFFFFFFFull));
  CHECK (! AcceptsAltered <uint16_t> (0, 0));
  CHECK (! AcceptsAltered <int32_t>  (0x3C, 0x7FFFFFF0));
  CHECK (! AcceptsAltered <int32_t>  (0x3C, -1));
  CHECK (! AcceptsAltered <uint16_t> (0x84, IMAGE_FILE_MACHINE_ARM64));

  // The same code, but in data
  Buffer data = DriverImage ();
  memcpy (data.data () + 0x1600, data.data () + kCodeOff, 0x40);
  Put <uint64_t> (data, entry + 0x28, 0x140005400ull);
  CHECK (! Accepts (data, &why) && Has (why, "no validation function"));

  Buffer b = DriverImage ();
  memcpy (b.data () + 0x2000, b.data () + entry, 0x38);
  CHECK (! Accepts (b, &why) && Has (why, "more than once"));

  // The command as the first and last thing in a file
  Buffer edge = DriverImage ();
  edge.resize (entry + 0x38);
  CHECK (! Accepts (edge));

  for (size_t n : { size_t (0), size_t (1), size_t (0x40), size_t (0x1001), size_t (0x1100) }) {
    Buffer cut = DriverImage ();
    cut.resize (n);
    CHECK (! Accepts (cut));
  }

  driver::Image image;
  CHECK (! image.Load (L"Z:\\does\\not\\exist.sys", why));
}

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------
static void TestRegistry (void)
{
  const std::wstring root = L"Software\\NvMpoTests_" + std::to_wstring (GetCurrentProcessId ());
  HKEY hKey = nullptr, hRead = nullptr;

  CHECK (RegCreateKeyExW (HKEY_CURRENT_USER, root.c_str (), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &hKey, nullptr) == ERROR_SUCCESS);
  if (! hKey) return;

  const DWORD other = 42;
  RegSetValueExW (hKey, L"Unrelated", 0, REG_DWORD, reinterpret_cast <const BYTE*> (&other), sizeof (other));

  mpo::Values v, a, b;
  a.control = 3; a.userControl = 0xD;
  b.control = 2; b.userControl = 0xD; b.maxPlanes = 4;

  CHECK (mpo::Read  (hKey, v) == ERROR_SUCCESS && v == mpo::Values { });
  CHECK (mpo::Write (hKey, a) == ERROR_SUCCESS && mpo::Read (hKey, v) == ERROR_SUCCESS && v == a);
  CHECK (mpo::Write (hKey, b) == ERROR_SUCCESS && mpo::Read (hKey, v) == ERROR_SUCCESS && v == b);
  CHECK (mpo::Write (hKey, mpo::Values { }) == ERROR_SUCCESS && mpo::Read (hKey, v) == ERROR_SUCCESS && v == mpo::Values { });
  CHECK (mpo::Write (hKey, mpo::Values { }) == ERROR_SUCCESS);

  DWORD data = 0, cb = sizeof (data);
  CHECK (RegGetValueW (hKey, nullptr, L"Unrelated", RRF_RT_REG_DWORD, nullptr, &data, &cb) == ERROR_SUCCESS && data == other);

  // Values of another type are not touched
  RegSetValueExW (hKey, mpo::kControl, 0, REG_SZ, reinterpret_cast <const BYTE*> (L"3"), 4);
  CHECK (mpo::Read (hKey, v) != ERROR_SUCCESS && mpo::Write (hKey, a) != ERROR_SUCCESS);
  RegDeleteValueW (hKey, mpo::kControl);

  CHECK (RegOpenKeyExW (HKEY_CURRENT_USER, root.c_str (), 0, KEY_QUERY_VALUE, &hRead) == ERROR_SUCCESS);
  CHECK (mpo::Write (hRead, a) == ERROR_ACCESS_DENIED && mpo::Read (hKey, v) == ERROR_SUCCESS && v == mpo::Values { });
  RegCloseKey (hRead);

  // Pending restarts
  const std::wstring boot = root + L"_Boot\\SinceBoot\\0000";
  const HKEY        cu = HKEY_CURRENT_USER;
  const mpo::Values none;
  mpo::Values       kept;

  CHECK (! mpo::IsRestartPending (cu, boot, 1, a));
  CHECK (mpo::KeepBaseline (cu, boot, none, 0) != ERROR_SUCCESS && ! mpo::ReadBaseline (cu, boot, 0, kept)); // Id is unknown
  CHECK (mpo::KeepBaseline (cu, boot, none, 1) == ERROR_SUCCESS);
  CHECK (! mpo::IsRestartPending (cu, boot, 1, none) && mpo::IsRestartPending (cu, boot, 1, a));
  CHECK (mpo::KeepBaseline (cu, boot, a, 1) == ERROR_SUCCESS); // Only the first one is kept
  CHECK (! mpo::IsRestartPending (cu, boot, 1, none) && mpo::IsRestartPending (cu, boot, 1, a));
  CHECK (mpo::ReadBaseline (cu, boot, 1, kept) && kept == none);
  CHECK (! mpo::ReadBaseline (cu, boot + L"x", 1, kept) && ! mpo::ReadBaseline (cu, boot, 0, kept));

  // The driver was restarted, which applied the changes
  CHECK (! mpo::IsRestartPending (cu, boot, 2, a) && ! mpo::ReadBaseline (cu, boot, 2, kept));
  CHECK (! mpo::IsRestartPending (cu, boot, 0x100000001ull, a)); // All of the id counts
  CHECK (mpo::KeepBaseline (cu, boot, a, 2) == ERROR_SUCCESS);
  CHECK (mpo::ReadBaseline (cu, boot, 2, kept) && kept == a && mpo::IsRestartPending (cu, boot, 2, b) && ! mpo::IsRestartPending (cu, boot, 2, a));
  CHECK (mpo::KeepBaseline (cu, boot, none, 2) == ERROR_SUCCESS && mpo::ReadBaseline (cu, boot, 2, kept) && kept == a);

  // Written by a version that did not keep the id
  HKEY hOld = nullptr;
  CHECK (RegOpenKeyExW (cu, boot.c_str (), 0, KEY_SET_VALUE, &hOld) == ERROR_SUCCESS);
  const uint64_t unknown = 0;
  CHECK (RegSetValueExW (hOld, mpo::kAdapterId, 0, REG_QWORD, reinterpret_cast <const BYTE*> (&unknown), sizeof (unknown)) == ERROR_SUCCESS);
  CHECK (! mpo::ReadBaseline (cu, boot, 0, kept));
  CHECK (RegDeleteValueW (hOld, mpo::kAdapterId) == ERROR_SUCCESS);
  RegCloseKey (hOld);
  CHECK (! mpo::ReadBaseline (cu, boot, 2, kept) && ! mpo::ReadBaseline (cu, boot, 0, kept));
  CHECK (mpo::KeepBaseline (cu, boot, b, 2) == ERROR_SUCCESS && mpo::ReadBaseline (cu, boot, 2, kept) && kept == b);

  // A volatile key cannot have children that are not
  HKEY hBoot = nullptr, hChild = nullptr;
  CHECK (RegOpenKeyExW (HKEY_CURRENT_USER, boot.c_str (), 0, KEY_ALL_ACCESS, &hBoot) == ERROR_SUCCESS);
  CHECK (RegCreateKeyExW (hBoot, L"x", 0, nullptr, 0, KEY_READ, nullptr, &hChild, nullptr) == ERROR_CHILD_MUST_BE_VOLATILE);
  RegCloseKey (hBoot);

  RegCloseKey (hKey);
  RegDeleteTreeW (HKEY_CURRENT_USER, (root + L"_Boot").c_str ());
  CHECK (RegDeleteTreeW (HKEY_CURRENT_USER, root.c_str ()) == ERROR_SUCCESS);
}

static void TestAdapter (void)
{
  CHECK (adapter::Tail (L"SYSTEM\\X\\{c}\\0006") == L"{c}\\0006" && adapter::Tail (L"{c}\\0006") == L"{c}\\0006");
  CHECK (adapter::Tail (L"").empty () && adapter::Tail (L"0006").empty () && adapter::Tail (L"\\0006").empty ());
  CHECK (  adapter::SameKey (L"SYSTEM\\ControlSet001\\Control\\Class\\{C}\\0006", L"SYSTEM\\CurrentControlSet\\Control\\Class\\{c}\\0006"));
  CHECK (! adapter::SameKey (L"X\\{c}\\0006", L"X\\{c}\\0007") && ! adapter::SameKey (L"X\\{c}\\0006", L"X\\{d}\\0006"));
  CHECK (! adapter::SameKey (L"", L"") && adapter::IdFromDriverKey (L"X\\{c}\\0006") == 0 && adapter::IdFromDriverKey (L"") == 0);

  const LUID luid = { 0x89ABCDEF, static_cast <LONG> (0x80000001) };
  CHECK (adapter::Id (luid) == 0x8000000189ABCDEFull);

  // An adapter has the same id through its key
  for (DWORD i = 0; ; i++)
  {
    DISPLAY_DEVICEW dd = { };
    dd.cb = sizeof (dd);
    if (! EnumDisplayDevicesW (nullptr, i, &dd, 0)) break;
    if (! (dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) || ! wcsstr (dd.DeviceID, L"VEN_10DE")) continue;

    struct { WCHAR name [32]; adapter::Handle hAdapter; LUID luid; UINT source; } open = { };
    wcscpy_s (open.name, dd.DeviceName);
    auto pOpen  = adapter::Gdi <LONG (APIENTRY *)(void*)>       ("D3DKMTOpenAdapterFromGdiDisplayName");
    auto pClose = adapter::Gdi <LONG (APIENTRY *)(const void*)> ("D3DKMTCloseAdapter");
    if (! pOpen || ! pClose || pOpen (&open) != 0) continue;

    const std::wstring key = adapter::DriverKey (open.hAdapter);
    CHECK (! key.empty () && adapter::Id (open.luid) != 0 && adapter::IdFromDriverKey (key) == adapter::Id (open.luid));
    pClose (&open.hAdapter);
  }
}

static bool Says (uint32_t bits, const wchar_t* what)
{
  mpo::Values v;
  v.control = mpo::Control_Custom;
  v.userControl = bits;
  return mpo::Describe (v).find (what) != std::wstring::npos;
}

static void TestDescriptions (void)
{
  for (uint32_t bits = 0; bits < 16; bits += 2) CHECK (Says (bits, L"MPO is off"));
  for (uint32_t bits : { 0x7u, 0xBu, 0xFu })    CHECK (Says (bits, L"fixed split"));
  CHECK (Says (0x1, L"one display") && Says (0x9, L"one display") && Says (0x3, L"its own planes"));
  CHECK (Says (0x5, L"borrow") && ! Says (0x5, L"reclaimed") && Says (0xD, L"reclaimed"));
}

int main (void)
{
  TestAnswers      ();
  TestText         ();
  TestGpu          ();
  TestJson         ();
  TestWindowsMpo   ();
  TestWatch        ();
  TestLive         ();
  TestProcesses    ();
  TestMonitor      ();
  TestReportFile   ();
  TestBackup       ();
  TestDriverFile   ();
  TestRegistry     ();
  TestAdapter      ();
  TestDescriptions ();

  printf ("%d checks, %d failed\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
