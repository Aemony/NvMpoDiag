// NvMpoDiag - Queries NVIDIA's display driver for why MPO is refused on a display.

#include "Query.h"
#include "ReportFile.h"

#include <fcntl.h>
#include <io.h>

struct Options : QueryOptions
{
  const wchar_t *load = nullptr, *output = nullptr, *report = nullptr;
};

static bool ParseOptions (int argc, wchar_t** argv, Options& o)
{
  for (int i = 1; i < argc; i++)
  {
    const bool more = (i + 1 < argc);
    if      (! wcscmp (argv [i], L"--verbose"))        o.verbose = true;
    else if (! wcscmp (argv [i], L"--dry-run"))        o.dry     = true; // Resolve everything, send nothing
    else if (! wcscmp (argv [i], L"--json"))           o.json    = true;
    else if (! wcscmp (argv [i], L"--output") && more) o.output  = argv [++i];
    else if (! wcscmp (argv [i], L"--report") && more) o.report  = argv [++i];
    else if (! wcscmp (argv [i], L"--dump")   && more) o.dump    = argv [++i];
    else if (! wcscmp (argv [i], L"--load")   && more) o.load    = argv [++i];
    else return false;
  }
  if (o.report && (o.json || o.dry || o.load))                       return false;
  if (o.report) o.verbose = true;
  return ! o.output || o.json;
}

static void PrintUsage (void)
{
  printf ("NvMpoDiag %s\n\nUsage: NvMpoDiag [options]\n\n"
          "  --verbose        Also print the individual fields\n"
          "  --json           Print JSON instead of text\n"
          "  --output <file>  Write the JSON to a new file instead\n"
          "  --report <file>  Also write everything to a new file, for bug reports\n"
          "  --dump <prefix>  Save the raw answers as <prefix>_<monitor>_<display>.bin\n"
          "  --load <file>    Print answers saved by --dump or --report, without contacting the driver\n"
          "  --dry-run        Resolve the displays but send nothing to the driver\n", NVMPO_VERSION_STRING);
}

static bool LoadAnswer (const Options& o, Run& run, const Buffer& buf)
{
  Result res;
  res.target   = At <uint32_t> (buf, 0x38);
  const bool ok = Interpret (buf, nullptr, res);
  res.source   = res.report.source;

  Append (res.device, "Target 0x%08X", res.target);
  Say (o, "\n" + res.device + "\n");
  if (ok)
  {
    // Other displays of the GPU are not a part of the file
    Gpu gpu;
    gpu.complete = false;
    gpu.Add (res.report);
    res.gpu = static_cast <int> (run.gpus.size ());
    run.gpus.push_back (gpu);

    Say (o, Summary (res.report) + (o.verbose ? Details (res.report, buf) : "") + Summary (gpu));
  }
  else Say (o, "  " + res.error + "\n");

  run.displays.push_back (res);
  return ok;
}

static bool LoadFile (const Options& o, Run& run)
{
  Buffer buf (reportfile::kMaxSize + 1, 0);

  FILE* f = nullptr;
  if (_wfopen_s (&f, o.load, L"rb") != 0 || ! f) { run.error = "Could not open " + Utf8 (o.load); return false; }
  buf.resize (fread (buf.data (), 1, buf.size (), f));
  fclose (f);

  std::vector <Buffer> answers;
  const std::string    text (buf.begin (), buf.end ());

  if (reportfile::IsReport (text) && buf.size () <= reportfile::kMaxSize)
  {
    if (! reportfile::ToAnswers (text, answers)) { run.error = Utf8 (o.load) + " is damaged.";      return false; }
    if (answers.empty ())                        { run.error = Utf8 (o.load) + " has no answers.";  return false; }
  }
  else answers.push_back (buf);

  for (const auto& a : answers)
    if (! IsSavedAnswer (a)) { run.error = Utf8 (o.load) + " is not a saved answer."; return false; }

  bool ok = true;
  Say (o, Utf8 (o.load) + "\n");
  for (const auto& a : answers) ok = LoadAnswer (o, run, a) && ok;
  return ok;
}

// The file must not exist, so that nothing can be overwritten by this elevated process
static bool WriteNew (const wchar_t* path, const std::string& text)
{
  HANDLE h = CreateFileW (path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;

  DWORD done = 0;
  const bool ok = WriteFile (h, text.data (), static_cast <DWORD> (text.size ()), &done, nullptr) && done == text.size ();
  CloseHandle (h);
  return ok;
}

static bool WriteReport (const Options& o, const Run& run, const std::string& text)
{
  std::string s = std::string (reportfile::kHeader) + "\n\n" + text + "\n--- JSON ---\n" + ToJson (run);
  for (const auto& d : run.displays)
    if (! d.answer.empty ()) s += reportfile::FromAnswer (d.device, d.answer);

  const bool ok = WriteNew (o.report, s);
  printf ("\n%s %s%s\n", ok ? "Saved" : "Could not write", Utf8 (o.report).c_str (), ok ? "" : ", does it exist already?");
  return ok;
}

int wmain (int argc, wchar_t** argv)
{
  PauseOnExit pause;
  Options     o;

  if (! ParseOptions (argc, argv, o)) { PrintUsage (); return 2; }

  setvbuf (stdout, nullptr, _IONBF, 0);
  SetConsoleOutputCP (CP_UTF8);

  std::string captured;
  if (o.report) o.capture = &captured;

  Run run;
  run.version    = NVMPO_VERSION_STRING;
  Session session;
  if (! o.load) Start (o, run, session, "NvMpoDiag");
  const bool ok  = o.load ? LoadFile (o, run) : Collect (o, run, session);
  pause.enabled  = ! o.json;

  if (! o.json)
  {
    if (! run.error.empty ()) Say (o, (run.displays.empty () ? "" : "\n") + run.error + "\n");
    if (o.report && ! WriteReport (o, run, captured)) return 3;
    return ok ? 0 : 1;
  }

  const std::string json = ToJson (run);
  if (o.output) return WriteNew (o.output, json) ? (ok ? 0 : 1) : 3;

  _setmode (_fileno (stdout), _O_BINARY);
  fwrite (json.data (), 1, json.size (), stdout);
  return ok ? 0 : 1;
}
