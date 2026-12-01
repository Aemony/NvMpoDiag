// Which process a plane shows, from events of Windows (ETW), and the planes themselves if the driver cannot be asked.
//
// The driver does not tell the process. Windows reports the surface that it flips to on a plane (266), and the
//   process that presents to a surface (201). Planes of the Desktop Window Manager have an event of their own (252).
//   Where a plane is shown (259) must be the same as what the driver reports, or the process is not named.
//
// Planes only have events when they are flipped or disabled, so those with a still image are not seen at first.

#pragma once

#include "../NvMpoDiag/Json.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <tdh.h>
#include <tlhelp32.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#pragma comment (lib, "advapi32.lib")
#pragma comment (lib, "tdh.lib")

namespace processes
{
  typedef std::array <int32_t, 4> Rect; // Left, top, right, bottom

  // What the events tell. Times are in units of 100 ns.
  class Tracker
  {
  public:
    void OnPresent (uint64_t surface, const std::string& process)
    {
      if (m_surfaces.size () >= 4096) m_surfaces.clear (); // They come back with the next frames
      m_surfaces [surface] = process;
    }

    void OnSurfaceFlip (uint32_t source, uint32_t plane, uint64_t surface, uint64_t time)
    {
      State& s = m_planes [{ source, plane }];
      s.claimed = time; s.surface = surface; s.process.clear ();
    }

    void OnProcessFlip (uint32_t source, uint32_t plane, const std::string& process, uint64_t time)
    {
      State& s = m_planes [{ source, plane }];
      s.claimed = time; s.surface = 0; s.process = process;
    }

    void OnShown (uint32_t source, uint32_t plane, const Rect& rect, uint64_t time, const Rect& image = { })
    {
      State& s = m_planes [{ source, plane }];
      s.rect = rect; s.image = image; s.shown = time;
    }

    void OnDisabled (uint32_t source, uint32_t plane) { m_planes.erase ({ source, plane }); }

    // Planes may have changed without an event
    void Forget (void) { m_planes.clear (); }

    std::vector <Plane> Seen (uint32_t source) const
    {
      std::vector <Plane> out;
      for (const auto& it : m_planes)
      {
        const State& s = it.second;
        if (it.first.first != source || s.shown == 0 || s.rect [2] <= s.rect [0] || s.rect [3] <= s.rect [1]) continue;

        Plane p = { };
        p.slot  = it.first.second;
        for (int i = 0; i < 4; i++) { p.v [1 + i] = s.image [i]; p.v [5 + i] = s.rect [i]; }
        p.owner = Owner (source, p.slot, s.rect);
        out.push_back (p);
      }
      return out;
    }

    // Empty if it is not known
    std::string Owner (uint32_t source, uint32_t plane, const Rect& rect) const
    {
      const auto it = m_planes.find ({ source, plane });
      if (it == m_planes.end ()) return "";

      const State& s = it->second;
      if (s.claimed == 0 || s.shown == 0 || s.rect != rect) return "";

      // Frames continue to be shown, but by something that has neither of the two events
      if (s.shown > s.claimed + kStale) return "";
      if (s.surface == 0) return s.process;

      const auto p = m_surfaces.find (s.surface);
      return p == m_surfaces.end () ? "" : p->second;
    }

  private:
    static constexpr uint64_t kStale = 10000000; // 1 second

    struct State
    {
      uint64_t    claimed = 0, shown = 0, surface = 0;
      std::string process;
      Rect        rect = { }, image = { }; // On the display, and the part of the image
    };

    std::map <std::pair <uint32_t, uint32_t>, State> m_planes;   // By source and plane
    std::map <uint64_t, std::string>                 m_surfaces;
  };

  inline void Annotate (Run& run, const Tracker& tracker)
  {
    for (auto& d : run.displays)
    {
      if (d.hasReport)
        for (auto& p : d.report.flip)
          p.owner = p.empty ? "" : tracker.Owner (d.source, p.slot, { p.v [5], p.v [6], p.v [7], p.v [8] });
      else if (d.gpu >= 0) // Otherwise its source is not known
      {
        d.hasEvents = true;
        d.events    = tracker.Seen (d.source);
      }
    }
  }

  // Differs if displays changed in a way that planes may not have survived
  inline std::string Layout (const Run& run)
  {
    std::string s;
    for (const auto& g : run.gpus) Append (s, "%llu;", static_cast <unsigned long long> (g.adapterId));
    for (const auto& d : run.displays) Append (s, "%s,%d,%u,%u,%u,%u;", d.device.c_str (), d.gpu, d.source, d.width, d.height, d.refresh);
    if (run.displayPower.value_or (1) == 0) s += "off";
    return s;
  }

  // Events have the number of a display on its adapter, but not which adapter that is
  inline bool IsSingleAdapter (void)
  {
    UINT32 nPaths = 0, nModes = 0;
    if (GetDisplayConfigBufferSizes (QDC_ONLY_ACTIVE_PATHS, &nPaths, &nModes) != ERROR_SUCCESS) return false;

    std::vector <DISPLAYCONFIG_PATH_INFO> paths (nPaths);
    std::vector <DISPLAYCONFIG_MODE_INFO> modes (nModes);
    if (QueryDisplayConfig (QDC_ONLY_ACTIVE_PATHS, &nPaths, paths.data (), &nModes, modes.data (), nullptr) != ERROR_SUCCESS) return false;

    for (UINT32 i = 1; i < nPaths; i++)
      if (memcmp (&paths [i].sourceInfo.adapterId, &paths [0].sourceInfo.adapterId, sizeof (LUID)) != 0) return false;
    return nPaths > 0;
  }

  class Session
  {
  public:
    // Returns why not, or null
    const char* Start (void)
    {
      StopByName (); // Of an instance that was terminated

      std::vector <BYTE> b;
      m_handle = 0;
      ULONG st = StartTraceW (&m_handle, kName, Properties (b));
      if (st == ERROR_ACCESS_DENIED)  return "Windows denied access to its events";
      if (st == ERROR_ALREADY_EXISTS) return "another instance uses the events, or was terminated while it did";
      if (st != ERROR_SUCCESS)        return "the event session could not be started";

      EVENT_TRACE_LOGFILEW log = { };
      log.LoggerName          = const_cast <wchar_t*> (kName);
      log.ProcessTraceMode    = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
      log.EventRecordCallback = OnEvent;
      log.Context             = this;
      m_consumer              = OpenTraceW (&log);

      if (m_consumer == INVALID_PROCESSTRACE_HANDLE ||
          Enable (kDxgKrnl, 0x8000000, { kDwmFlip, kShown, kSurfaceFlip }) != ERROR_SUCCESS ||
          Enable (kWin32k,  0x1000,    { kPresent })                       != ERROR_SUCCESS)
      {
        Stop ();
        return "the events could not be enabled";
      }

      m_ended  = false;
      m_thread = std::thread ([this] { ProcessTrace (&m_consumer, 1, nullptr, nullptr); m_ended = true; });
      return nullptr;
    }

    void Stop (void)
    {
      if (m_handle != 0) { std::vector <BYTE> b; ControlTraceW (m_handle, nullptr, Properties (b), EVENT_TRACE_CONTROL_STOP); }
      if (m_thread.joinable ()) m_thread.join ();
      if (m_consumer != INVALID_PROCESSTRACE_HANDLE) CloseTrace (m_consumer);
      m_handle   = 0;
      m_consumer = INVALID_PROCESSTRACE_HANDLE;
    }

    ~Session (void) { Stop (); }

    // Windows otherwise delivers events once per second
    void Flush (void)
    {
      if (m_handle == 0) return;
      std::vector <BYTE> b;
      auto* p = Properties (b);
      if (ControlTraceW (m_handle, nullptr, p, EVENT_TRACE_CONTROL_FLUSH) == ERROR_SUCCESS)
      {
        const ULONG lost = p->EventsLost + p->RealTimeBuffersLost;
        if (lost != m_lost)
        {
          std::lock_guard <std::mutex> lock (m_mutex);
          m_lost = lost;
          m_tracker.Forget ();
        }
      }
      Sleep (20);
    }

    void Annotate (Run& run)
    {
      if (m_handle == 0 || m_ended) return;
      std::lock_guard <std::mutex> lock (m_mutex);

      const std::string layout = Layout (run);
      if (layout != m_layout && ! m_layout.empty ()) m_tracker.Forget ();
      m_layout = layout;
      processes::Annotate (run, m_tracker);
    }

    // Something else stopped it
    bool HasEnded (void) const { return m_handle != 0 && m_ended; }

    static void StopByName (void)
    {
      std::vector <BYTE> b;
      ControlTraceW (0, kName, Properties (b), EVENT_TRACE_CONTROL_STOP);
    }

  private:
    static constexpr wchar_t kName [] = L"NvMpoMon";
    static constexpr GUID    kDxgKrnl = { 0x802ec45a, 0x1e99, 0x4b83, { 0x99, 0x20, 0x87, 0xc9, 0x82, 0x77, 0xba, 0x9d } };
    static constexpr GUID    kWin32k  = { 0x8c416c79, 0xd49b, 0x4f01, { 0xa4, 0x67, 0xe5, 0x6d, 0x3a, 0xa8, 0x23, 0x4c } };

    static constexpr USHORT  kPresent = 201, kDwmFlip = 252, kShown = 259, kSurfaceFlip = 266;

    TRACEHANDLE        m_handle   = 0, m_consumer = INVALID_PROCESSTRACE_HANDLE;
    std::thread        m_thread;
    std::atomic <bool> m_ended    { false };
    std::mutex         m_mutex;
    Tracker            m_tracker;
    std::string        m_layout;
    ULONG              m_lost     = 0;

    struct Process { std::string text; uint64_t checked = 0; };
    std::map <DWORD, Process> m_names; // Only used by the thread

    static EVENT_TRACE_PROPERTIES* Properties (std::vector <BYTE>& b)
    {
      b.assign (sizeof (EVENT_TRACE_PROPERTIES) + 2048, 0);
      auto* p = reinterpret_cast <EVENT_TRACE_PROPERTIES*> (b.data ());
      p->Wnode.BufferSize    = static_cast <ULONG> (b.size ());
      p->Wnode.Flags         = WNODE_FLAG_TRACED_GUID;
      p->Wnode.ClientContext = 1;
      p->LogFileMode         = EVENT_TRACE_REAL_TIME_MODE;
      p->LoggerNameOffset    = sizeof (EVENT_TRACE_PROPERTIES);
      p->BufferSize          = 64;
      p->MinimumBuffers      = 32;
      p->MaximumBuffers      = 128;
      return p;
    }

    ULONG Enable (const GUID& provider, ULONGLONG keyword, const std::vector <USHORT>& ids)
    {
      const size_t       cb = FIELD_OFFSET (EVENT_FILTER_EVENT_ID, Events) + ids.size () * sizeof (USHORT);
      std::vector <BYTE> b (cb + sizeof (EVENT_FILTER_EVENT_ID), 0);
      auto* f     = reinterpret_cast <EVENT_FILTER_EVENT_ID*> (b.data ());
      f->FilterIn = TRUE;
      f->Count    = static_cast <USHORT> (ids.size ());
      memcpy (f->Events, ids.data (), ids.size () * sizeof (USHORT));

      EVENT_FILTER_DESCRIPTOR desc = { };
      desc.Ptr  = reinterpret_cast <ULONGLONG> (f);
      desc.Size = static_cast <ULONG> (cb);
      desc.Type = EVENT_FILTER_TYPE_EVENT_ID;

      ENABLE_TRACE_PARAMETERS params = { };
      params.Version          = ENABLE_TRACE_PARAMETERS_VERSION_2;
      params.EnableFilterDesc = &desc;
      params.FilterDescCount  = 1;
      return EnableTraceEx2 (m_handle, &provider, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, keyword, 0, 0, &params);
    }

    // By name, as the layout differs between versions of Windows
    template <typename T> static bool Get (EVENT_RECORD* e, const wchar_t* name, T& out)
    {
      PROPERTY_DATA_DESCRIPTOR d = { };
      d.PropertyName = reinterpret_cast <ULONGLONG> (name);
      d.ArrayIndex   = ULONG_MAX;
      ULONG cb = 0;
      return TdhGetPropertySize (e, 0, nullptr, 1, &d, &cb) == ERROR_SUCCESS && cb == sizeof (T) &&
             TdhGetProperty     (e, 0, nullptr, 1, &d, cb, reinterpret_cast <BYTE*> (&out)) == ERROR_SUCCESS;
    }

    // Name and id. The name is looked up again after some time, as ids are reused.
    std::string Name (DWORD pid, uint64_t time)
    {
      Process& p = m_names [pid];
      if (! p.text.empty () && time < p.checked + 100000000) return p.text;

      std::string name = "process";
      HANDLE      h    = CreateToolhelp32Snapshot (TH32CS_SNAPPROCESS, 0);
      if (h != INVALID_HANDLE_VALUE)
      {
        PROCESSENTRY32W pe = { };
        pe.dwSize = sizeof (pe);
        for (BOOL ok = Process32FirstW (h, &pe); ok; ok = Process32NextW (h, &pe))
        {
          if (pe.th32ProcessID != pid) continue;
          char utf8 [MAX_PATH * 4] = { };
          if (WideCharToMultiByte (CP_UTF8, 0, pe.szExeFile, -1, utf8, sizeof (utf8), nullptr, nullptr) > 1) name = utf8;
          break;
        }
        CloseHandle (h);
      }
      p.text    = name + " (" + std::to_string (pid) + ")";
      p.checked = time;
      return p.text;
    }

    void Handle (EVENT_RECORD* e)
    {
      const USHORT   id   = e->EventHeader.EventDescriptor.Id;
      const uint64_t time = static_cast <uint64_t> (e->EventHeader.TimeStamp.QuadPart);

      if (IsEqualGUID (e->EventHeader.ProviderId, kWin32k))
      {
        uint64_t surface = 0;
        if (id != kPresent || ! Get (e, L"CompositionSurfaceLuid", surface) || surface == 0) return;
        const std::string name = Name (e->EventHeader.ProcessId, time);
        std::lock_guard <std::mutex> lock (m_mutex);
        m_tracker.OnPresent (surface, name);
        return;
      }
      if (! IsEqualGUID (e->EventHeader.ProviderId, kDxgKrnl)) return;

      uint32_t source = 0, plane = 0, enabled = 1;
      if (! Get (e, L"VidPnSourceId", source) || ! Get (e, id == kSurfaceFlip ? L"PlaneIndex" : L"LayerIndex", plane)) return;

      if (id == kSurfaceFlip)
      {
        uint64_t surface = 0;
        if (! Get (e, L"CompositionSurfaceLuid", surface) || surface == 0) return;
        std::lock_guard <std::mutex> lock (m_mutex);
        m_tracker.OnSurfaceFlip (source, plane, surface, time);
        return;
      }
      if (id != kDwmFlip && id != kShown) return;

      Rect rect = { }, image = { };
      if (! Get (e, L"Enabled", enabled)) return;
      if (enabled && id == kShown && ! (Get (e, L"DstRect.left",  rect  [0]) && Get (e, L"DstRect.top",    rect  [1]) &&
                                        Get (e, L"DstRect.right", rect  [2]) && Get (e, L"DstRect.bottom", rect  [3]) &&
                                        Get (e, L"SrcRect.left",  image [0]) && Get (e, L"SrcRect.top",    image [1]) &&
                                        Get (e, L"SrcRect.right", image [2]) && Get (e, L"SrcRect.bottom", image [3]))) return;

      // Logged by the process itself. The other two of the kernel can be logged by any process.
      const std::string name = (enabled && id == kDwmFlip) ? Name (e->EventHeader.ProcessId, time) : "";

      std::lock_guard <std::mutex> lock (m_mutex);
      if      (! enabled)      m_tracker.OnDisabled    (source, plane);
      else if (id == kDwmFlip) m_tracker.OnProcessFlip (source, plane, name, time);
      else                     m_tracker.OnShown       (source, plane, rect, time, image);
    }

    static void WINAPI OnEvent (EVENT_RECORD* e)
    {
      static_cast <Session*> (e->UserContext)->Handle (e);
    }
  };
}
