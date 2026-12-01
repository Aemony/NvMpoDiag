// NvMpoMon - Shows the planes that displays use while it is running.

#include "../NvMpoDiag/Query.h"
#include "Live.h"
#include "Watch.h"

static void PrintUsage (void)
{
  printf ("NvMpoMon %s\n\nUsage: NvMpoMon [--watch]\n\n"
          "Shows the planes that are in use now, until Ctrl+C is pressed.\n\n"
          "  --watch          Print what changes instead\n", NVMPO_VERSION_STRING);
}

static HANDLE g_stop = nullptr;

static BOOL WINAPI OnConsoleControl (DWORD type)
{
  if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) return FALSE;
  SetEvent (g_stop);
  return TRUE;
}

// Prints changes until it is stopped
static void Watch (const QueryOptions& options, Run run, Session& session)
{
  g_stop = CreateEventW (nullptr, TRUE, FALSE, nullptr);
  if (! g_stop || ! SetConsoleCtrlHandler (OnConsoleControl, TRUE)) { Say (options, "\nWatching is unavailable.\n"); return; }
  Say (options, "\nWatching for changes every second. Press Ctrl+C to stop.\n");

  QueryOptions quiet = options;
  quiet.quiet   = true;

  // Of the first run, and not a part of those that follow
  const std::string reason = session.ask ? "" : run.error;

  while (WaitForSingleObject (g_stop, 1000) == WAIT_TIMEOUT)
  {
    Run now;
    now.error = reason;
    Collect (quiet, now, session);

    const std::string changes = watch::Changes (run, now);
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
static bool Live (const QueryOptions& options, const Run& run, Session& session, PauseOnExit& pause)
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

    SYSTEMTIME  t = { };
    std::string title;
    GetLocalTime (&t);
    Append (title, "[%02u:%02u:%02u] NVIDIA driver %s%s, Ctrl+C stops", t.wHour, t.wMinute, t.wSecond, run.driver.empty () ? "unknown" : run.driver.c_str (),
            session.ask && ! run.verified ? " (not verified, may be wrong)" : "");
    lines = live::View (now, title);

    CONSOLE_SCREEN_BUFFER_INFO info = { };
    if (GetConsoleScreenBufferInfo (hOut, &info))
      Write (live::Frame (lines, info.srWindow.Right - info.srWindow.Left + 1, info.srWindow.Bottom - info.srWindow.Top + 1));
  }
  while (WaitForSingleObject (g_stop, 500) == WAIT_TIMEOUT);

  Write ("\x1b[?25h\x1b[?1049l");
  SetConsoleMode (hOut, mode);
  pause.enabled = ! ok;

  // The last state remains after the screen is gone
  std::string last = "\n";
  for (const auto& line : lines) last += live::Cut (line, SIZE_MAX) + "\n";
  Say (options, last);
  return ok;
}

int wmain (int argc, wchar_t** argv)
{
  PauseOnExit pause;

  const bool watch = (argc == 2 && ! wcscmp (argv [1], L"--watch"));
  if (argc > 1 && ! watch) { PrintUsage (); return 2; }

  setvbuf (stdout, nullptr, _IONBF, 0);
  SetConsoleOutputCP (CP_UTF8);

  QueryOptions o;
  Run          run;
  Session      session;
  run.version = NVMPO_VERSION_STRING;
  Start (o, run, session, "NvMpoMon");

  if (! watch) return Live (o, run, session, pause) ? 0 : 1;

  const bool ok = Collect (o, run, session);
  if (! run.error.empty ()) Say (o, (run.displays.empty () ? "" : "\n") + run.error + "\n");
  Watch (o, run, session);
  pause.enabled = false;
  return ok ? 0 : 1;
}
