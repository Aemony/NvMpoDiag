// NvMpoMon - Shows the planes that displays use while it is running.

#include "../NvMpoDiag/Query.h"
#include "Live.h"
#include "Processes.h"
#include "Watch.h"

#include <objbase.h>
#include <shellapi.h>

#pragma comment (lib, "ole32.lib")
#pragma comment (lib, "shell32.lib")

static void PrintUsage (void)
{
  printf ("NvMpoMon %s\n\nUsage: NvMpoMon [options]\n\n"
          "Shows the planes that are in use now, until Ctrl+C is pressed.\n\n"
          "  --watch          Print what changes instead\n"
          "  --no-names       Do not use events of Windows, which have the names of processes\n"
          "  --no-elevate     Do not ask for administrator rights\n", NVMPO_VERSION_STRING);
}

// The window that the user sees. Windows shows the prompt in the background if its owner is not in the foreground.
static HWND VisibleWindow (void)
{
  DWORD      pids [2] = { };
  const bool own      = (GetConsoleProcessList (pids, 2) == 1);

  // In a terminal, the window of the console is a hidden one that is owned by that of the terminal,
  //   but if this process just opened the terminal, it only is so after a moment
  for (int i = 0; i < 20; i++)
  {
    const HWND console = GetConsoleWindow ();
    const HWND owner   = console ? GetAncestor (console, GA_ROOTOWNER) : nullptr;
    if (owner && IsWindowVisible (owner)) return owner;
    if (! own) break;
    Sleep (50);
  }
  return GetForegroundWindow (); // Not all terminals own it
}

// Starts this application again as administrator, in a window of its own. Returns false if that failed or was declined.
static bool StartElevated (bool watch, bool lookUp)
{
  std::vector <wchar_t> path (32768, 0);
  const DWORD           n = GetModuleFileNameW (nullptr, path.data (), static_cast <DWORD> (path.size ()));
  if (n == 0 || n >= path.size ()) return false;

  std::wstring args = L"--elevated"; // Must not end up here again, even if it is not. The prompt shows this to the user.
  if (watch)    args += L" --watch";
  if (! lookUp) args += L" --no-names";

  const bool com = SUCCEEDED (CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));

  SHELLEXECUTEINFOW info = { };
  info.cbSize       = sizeof (info);
  info.fMask        = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  info.hwnd         = VisibleWindow ();
  info.lpVerb       = L"runas";
  info.lpFile       = path.data ();
  info.lpParameters = args.c_str ();
  info.nShow        = SW_SHOWNORMAL;

  const bool ok = ShellExecuteExW (&info) != FALSE;
  if (com) CoUninitialize ();
  return ok;
}

static HANDLE g_stop = nullptr;
static bool   g_names = false; // This process has an event session

// The names of processes, if they are available
struct Names
{
  processes::Session session;
  std::string        what;           // That is unavailable
  std::string        note;           // Why it is, or empty
  bool               started = false;

  // Without the driver, the planes come from the events as well
  void Start (bool driver)
  {
    what = driver ? "Process names" : "Planes and process names";
    const char* why = session.Start ();
    g_names = started = (why == nullptr);
    if (why) Explain (why);
  }

  void Explain (const char* why) { note = what + " are unavailable: " + why + "."; }

  void Flush (void) { if (started) session.Flush (); }

  void Annotate (Run& run)
  {
    if (! started) return;
    if      (session.HasEnded ())              Explain ("the event session was stopped");
    else if (! processes::IsSingleAdapter ())  Explain ("displays are connected to several graphics cards");
    else                                     { note.clear (); session.Annotate (run); }
  }
};

static BOOL WINAPI OnConsoleControl (DWORD type)
{
  // The process ends right after the other events, but the event session of Windows would not
  if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) { if (g_names) processes::Session::StopByName (); return FALSE; }
  SetEvent (g_stop);
  return TRUE;
}

// Prints changes until it is stopped
static void Watch (const QueryOptions& options, Run run, Session& session, Names& names)
{
  g_stop = CreateEventW (nullptr, TRUE, FALSE, nullptr);
  if (! g_stop || ! SetConsoleCtrlHandler (OnConsoleControl, TRUE)) { Say (options, "\nWatching is unavailable.\n"); return; }
  Say (options, "\nWatching for changes every second. Press Ctrl+C to stop.\n");

  QueryOptions quiet = options;
  quiet.quiet   = true;

  // Of the first run, and not a part of those that follow
  const std::string reason = session.ask ? "" : run.error;

  std::string       note   = names.note;

  while (WaitForSingleObject (g_stop, 1000) == WAIT_TIMEOUT)
  {
    Run now;
    now.error = reason;
    Collect (quiet, now, session);
    names.Flush ();
    names.Annotate (now);

    std::string changes = watch::Changes (run, now);
    if (names.note != note) { note = names.note; changes += (note.empty () ? names.what + " are available again." : note) + "\n"; }
    if (! changes.empty ())
    {
      SYSTEMTIME  t = { };
      std::string stamp;
      GetLocalTime (&t);
      Append (stamp, "\n[%02u:%02u:%02u]\n", t.wHour, t.wMinute, t.wSecond);
      Say (options, stamp + changes);
    }
    run = now;
  }
  Say (options, "\nStopped.\n");
}

// Draws the current state over the previous one until it is stopped. Returns false if the console cannot do that,
//   or if the last state is incomplete.
static bool Live (const QueryOptions& options, const Run& run, Session& session, Names& names, PauseOnExit& pause)
{
  HANDLE hOut = GetStdHandle (STD_OUTPUT_HANDLE);
  DWORD  mode = 0;
  if (! GetConsoleMode (hOut, &mode)) { printf ("\nThe live view needs a console. Use --watch to write to a file.\n"); return false; }

  g_stop = CreateEventW (nullptr, TRUE, FALSE, nullptr);
  if (! g_stop || ! SetConsoleCtrlHandler (OnConsoleControl, TRUE) ||
      ! SetConsoleMode (hOut, mode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) { printf ("\nThe live view is unavailable.\n"); return false; }

  auto Write = [&](const std::string& s) { DWORD n = 0; WriteFile (hOut, s.data (), static_cast <DWORD> (s.size ()), &n, nullptr); };

  QueryOptions quiet = options;
  quiet.quiet   = true;

  const std::string reason = session.ask ? "" : run.error;
  live::Lines       lines;
  bool              ok     = false;

  Write ("\x1b[?1049h\x1b[?25l"); // The screen of full-screen applications, without a cursor
  do
  {
    Run now;
    now.error = reason;
    ok        = Collect (quiet, now, session);
    names.Flush ();
    names.Annotate (now);

    SYSTEMTIME  t = { };
    std::string title;
    GetLocalTime (&t);
    Append (title, "[%02u:%02u:%02u] ", t.wHour, t.wMinute, t.wSecond);
    if (! run.driver.empty ()) title += "NVIDIA driver " + run.driver + (session.ask && ! run.verified ? " (not verified, may be wrong), " : ", ");
    title += "Ctrl+C stops";
    lines = live::View (now, title, names.note);

    CONSOLE_SCREEN_BUFFER_INFO info = { };
    if (GetConsoleScreenBufferInfo (hOut, &info))
      Write (live::Frame (lines, info.srWindow.Right - info.srWindow.Left + 1, info.srWindow.Bottom - info.srWindow.Top + 1));
  }
  while (WaitForSingleObject (g_stop, 500) == WAIT_TIMEOUT);

  Write ("\x1b[?25h\x1b[?1049l");
  SetConsoleMode (hOut, mode);
  pause.enabled = ! ok && ! names.started;

  // The last state remains after the screen is gone
  std::string last = "\n";
  for (const auto& line : lines) last += live::Cut (line, SIZE_MAX) + "\n";
  Say (options, last);
  return ok;
}

int wmain (int argc, wchar_t** argv)
{
  PauseOnExit pause;

  bool watch = false, lookUp = true, elevate = true;
  for (int i = 1; i < argc; i++)
  {
    if      (! wcscmp (argv [i], L"--watch"))      watch   = true;
    else if (! wcscmp (argv [i], L"--no-names"))   lookUp  = false;
    else if (! wcscmp (argv [i], L"--no-elevate")) elevate = false;
    else if (! wcscmp (argv [i], L"--elevated"))   elevate = false; // Not an option of the user
    else { PrintUsage (); return 2; }
  }

  // Not if the output is redirected, as it would not be for the other process
  DWORD mode = 0;
  if (elevate && ! IsElevated () && GetConsoleMode (GetStdHandle (STD_OUTPUT_HANDLE), &mode))
  {
    printf ("Asking for administrator rights, which the driver and events of Windows require . . .\n");
    if (StartElevated (watch, lookUp)) { pause.enabled = false; return 0; }
    printf ("Continuing without them.\n\n");
  }

  setvbuf (stdout, nullptr, _IONBF, 0);
  SetConsoleOutputCP (CP_UTF8);

  QueryOptions o;
  o.all = true;
  Run          run;
  Session      session;
  run.version = NVMPO_VERSION_STRING;
  Start (o, run, session, "NvMpoMon");

  Names names;
  if (lookUp) names.Start (session.ask);
  if (! watch) return Live (o, run, session, names, pause) ? 0 : 1;

  const bool ok = Collect (o, run, session);
  if (! run.error.empty ()) Say (o, (run.displays.empty () ? "" : "\n") + run.error + "\n");
  if (! names.note.empty ()) Say (o, "\n" + names.note + "\n");
  Watch (o, run, session, names);
  pause.enabled = false;
  return ok ? 0 : 1;
}
