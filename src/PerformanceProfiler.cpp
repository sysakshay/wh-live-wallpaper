// ============================================================================
// PerformanceProfiler.cpp
// Professional-Grade Runtime Profiling & Diagnostics System for Windhawk Mods
// ============================================================================
//
// Implements high-precision QPC timing, circular ring buffer statistics,
// psapi process memory queries, DXGI VRAM tracking, bottleneck detection,
// periodic 5-second logging, and live on-screen overlay rendering.
// ============================================================================

#include "PerformanceProfiler.h"
#include <psapi.h>
#include <stdio.h>

// ----------------------------------------------------------------------------
// Static Profiler State
// ----------------------------------------------------------------------------
std::atomic<ProfilerMode> Profiler::g_mode{ProfilerMode::Disabled};

namespace {
LARGE_INTEGER s_qpcFreq = {};
double s_ticksPerMs = 1.0;

// Rolling histories
RollingHistory<60> s_history60;

// Named section timers
struct SectionEntry {
  const char *rawPtr;
  char name[64];
  SectionTimer timer;
};
SectionEntry s_sections[16] = {};
int s_numSections = 0;

// Section call stack (supports up to 8 nested BeginSection/EndSection levels)
struct SectionStackItem {
  SectionTimer *timer;
  LONGLONG startTicks;
};
SectionStackItem s_sectionStack[8] = {};
int s_stackDepth = 0;

// Frame timing state
LONGLONG s_frameStartTicks = 0;
DWORD s_currentFrameNum = 0;
LONGLONG s_lastLogTicks = 0;
LONGLONG s_lastCPUCheckTicks = 0;
LONGLONG s_lastTickRateWindowTicks = 0;
UINT32 s_tickCallCountInWindow = 0;
LONGLONG s_lastFramePresentTicks = 0;
LONGLONG s_fpsWindowStartTicks = 0;
UINT32 s_fpsWindowFrames = 0;
float s_lastHudDrawMs = 0.0f;

// CPU utilization tracking
ULONGLONG s_lastProcessTime = 0;
ULONGLONG s_lastThreadTime = 0;
int s_numProcessors = 1;

// Global diagnostic structures
CPUStats s_cpuStats = {};
GPUStats s_gpuStats = {};
MemoryStats s_memStats = {};
VideoStats s_videoStats = {};
RenderingStats s_renderStats = {};
DeviceHealth s_deviceHealth = {};
WindowsState s_winState = {};
ResourceStats s_resourceStats = {};

// DXGI adapter reference for VRAM queries
[[clang::no_destroy]] ComPtr<IDXGIAdapter3> s_dxgiAdapter3;

// Cached D3D11 device and offscreen texture for overlay rendering when backbuffer is flip-model
[[clang::no_destroy]] ComPtr<ID3D11Device> s_d3dDevice;
[[clang::no_destroy]] ComPtr<ID3D11DeviceContext> s_d3dContext;
[[clang::no_destroy]] ComPtr<ID3D11Texture2D> s_overlayTexture;

// Cached overlay lines and GDI font handles
struct OverlayCache {
  enum class RowKind { Normal, Section, Spacer };
  struct Line {
    wchar_t text[128];
    wchar_t rightText[48];
    COLORREF color;
    COLORREF rightColor;
    RowKind kind;
  } lines[24];
  int numLines = 0;
  wchar_t statusBadge[32] = L"OPTIMAL";
  COLORREF statusColor = RGB(90, 235, 130);
  LONGLONG lastUpdateTicks = 0;
  HFONT hFontRegular = nullptr;
  HFONT hFontBold = nullptr;

  void ReleaseFonts() {
    if (hFontRegular) {
      DeleteObject(hFontRegular);
      hFontRegular = nullptr;
    }
    if (hFontBold) {
      DeleteObject(hFontBold);
      hFontBold = nullptr;
    }
  }

  ~OverlayCache() { ReleaseFonts(); }
};
OverlayCache s_overlayCache;

// Helper to retrieve or register a section by name without allocations
SectionTimer *GetOrRegisterSection(const char *name) {
  for (int i = 0; i < s_numSections; ++i) {
    if (s_sections[i].rawPtr == name || strcmp(s_sections[i].name, name) == 0) {
      return &s_sections[i].timer;
    }
  }
  if (s_numSections < 16) {
    int idx = s_numSections++;
    s_sections[idx].rawPtr = name;
    strncpy(s_sections[idx].name, name, sizeof(s_sections[idx].name) - 1);
    s_sections[idx].name[sizeof(s_sections[idx].name) - 1] = '\0';
    s_sections[idx].timer.Reset();
    return &s_sections[idx].timer;
  }
  return nullptr;
}

// Converts FILETIME pair (kernel + user) to 100ns units
ULONGLONG FileTimeToULL(const FILETIME &ftKernel, const FILETIME &ftUser) {
  ULARGE_INTEGER uKernel, uUser;
  uKernel.LowPart = ftKernel.dwLowDateTime;
  uKernel.HighPart = ftKernel.dwHighDateTime;
  uUser.LowPart = ftUser.dwLowDateTime;
  uUser.HighPart = ftUser.dwHighDateTime;
  return uKernel.QuadPart + uUser.QuadPart;
}

void FormatBudgetBar(float ratio, wchar_t *buf, size_t bufChars) {
  constexpr int kWidth = 10;
  int filled = static_cast<int>(ratio * kWidth + 0.5f);
  if (ratio > 0.0f && filled == 0)
    filled = 1;
  if (filled < 0)
    filled = 0;
  if (filled > kWidth)
    filled = kWidth;
  if (bufChars < kWidth + 3)
    return;
  buf[0] = L'[';
  for (int i = 0; i < kWidth; ++i) {
    buf[1 + i] = (i < filled) ? L'=' : L'-';
  }
  buf[1 + kWidth] = L']';
  buf[2 + kWidth] = L'\0';
}
} // namespace

// ----------------------------------------------------------------------------
// Initialization & Shutdown
// ----------------------------------------------------------------------------
void Profiler::Initialize(ID3D11Device *device, IDXGISwapChain *swapChain) {
  QueryPerformanceFrequency(&s_qpcFreq);
  if (s_qpcFreq.QuadPart > 0) {
    s_ticksPerMs = static_cast<double>(s_qpcFreq.QuadPart) / 1000.0;
  }

  SYSTEM_INFO sysInfo = {};
  GetSystemInfo(&sysInfo);
  s_numProcessors =
      sysInfo.dwNumberOfProcessors > 0 ? sysInfo.dwNumberOfProcessors : 1;

  s_history60.Reset();
  s_numSections = 0;
  s_stackDepth = 0;
  s_frameStartTicks = 0;
  s_lastFramePresentTicks = 0;
  s_fpsWindowStartTicks = 0;
  s_fpsWindowFrames = 0;
  s_lastHudDrawMs = 0.0f;

  s_d3dDevice.Reset();
  s_d3dContext.Reset();
  s_overlayTexture.Reset();
  if (device) {
    s_d3dDevice = device;
    device->GetImmediateContext(&s_d3dContext);
  }

  // Attempt to acquire IDXGIAdapter3 for video memory queries
  s_dxgiAdapter3.Reset();
  if (device) {
    ComPtr<IDXGIDevice> dxgiDevice;
    if (SUCCEEDED(
            device->QueryInterface(__uuidof(IDXGIDevice), (void **)&dxgiDevice))) {
      ComPtr<IDXGIAdapter> dxgiAdapter;
      if (SUCCEEDED(dxgiDevice->GetAdapter(&dxgiAdapter))) {
        dxgiAdapter->QueryInterface(__uuidof(IDXGIAdapter3),
                                    (void **)&s_dxgiAdapter3);
      }
    }
  }

  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  s_lastLogTicks = now.QuadPart;
  s_lastCPUCheckTicks = now.QuadPart;

  FILETIME ftCreation, ftExit, ftKernel, ftUser;
  if (GetProcessTimes(GetCurrentProcess(), &ftCreation, &ftExit, &ftKernel,
                      &ftUser)) {
    s_lastProcessTime = FileTimeToULL(ftKernel, ftUser);
  }
  if (GetThreadTimes(GetCurrentThread(), &ftCreation, &ftExit, &ftKernel,
                     &ftUser)) {
    s_lastThreadTime = FileTimeToULL(ftKernel, ftUser);
  }

  Wh_Log(L"PerformanceProfiler: Initialized (Frequency: %lld Hz, Processors: "
         L"%d, VRAM Query Supported: %d)",
         s_qpcFreq.QuadPart, s_numProcessors,
         s_dxgiAdapter3.Get() != nullptr ? 1 : 0);
}

void Profiler::Shutdown() {
  s_overlayCache.ReleaseFonts();
  s_dxgiAdapter3.Reset();
  s_d3dDevice.Reset();
  s_d3dContext.Reset();
  s_overlayTexture.Reset();
  s_history60.Reset();
  Wh_Log(L"PerformanceProfiler: Shutdown complete");
}

void Profiler::SetMode(ProfilerMode mode) {
  ProfilerMode old = g_mode.exchange(mode, std::memory_order_relaxed);
  if (old != mode) {
    if (mode == ProfilerMode::Disabled) {
      s_overlayTexture.Reset();
      s_overlayCache.ReleaseFonts();
    } else {
      s_overlayCache.lastUpdateTicks = 0;
    }
    const wchar_t *statusStr = (mode == ProfilerMode::Disabled) ? L"OFF" : L"ON";
    Wh_Log(L"PerformanceProfiler: Toggled %s", statusStr);
  }
}

void Profiler::CycleMode() {
  static ULONGLONG s_lastCycleTick = 0;
  ULONGLONG now = GetTickCount64();
  if (now - s_lastCycleTick < 250) {
    return;
  }
  s_lastCycleTick = now;

  ProfilerMode current = GetMode();
  ProfilerMode next = (current == ProfilerMode::Disabled) ? ProfilerMode::Overlay : ProfilerMode::Disabled;
  SetMode(next);
}

// ----------------------------------------------------------------------------
// Frame & Section Bracket Implementations
// ----------------------------------------------------------------------------
void Profiler::RecordTickCallImpl() {
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  if (s_lastTickRateWindowTicks == 0) {
    s_lastTickRateWindowTicks = now.QuadPart;
  }
  s_tickCallCountInWindow++;
  LONGLONG elapsed = now.QuadPart - s_lastTickRateWindowTicks;
  if (elapsed >= s_qpcFreq.QuadPart / 2) {
    s_renderStats.tickRate =
        static_cast<float>(s_tickCallCountInWindow) * static_cast<float>(s_qpcFreq.QuadPart) / static_cast<float>(elapsed);
    s_tickCallCountInWindow = 0;
    s_lastTickRateWindowTicks = now.QuadPart;
  }
}

void Profiler::BeginFrameImpl(DWORD frameNumber) {
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  s_frameStartTicks = now.QuadPart;
  s_currentFrameNum = frameNumber;
  s_stackDepth = 0; // Reset stack safety guard
  s_lastHudDrawMs = 0.0f;

  // Update CPU & Memory statistics periodically (~every 250 ms)
  if (s_frameStartTicks - s_lastCPUCheckTicks >=
      static_cast<LONGLONG>(s_qpcFreq.QuadPart * 0.25)) {
    RecordCPU();
    RecordMemory();
    s_lastCPUCheckTicks = s_frameStartTicks;
  }
}

void Profiler::EndFrameImpl() {
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  LONGLONG deltaTicks = now.QuadPart - s_frameStartTicks;
  float totalCpuMs = static_cast<float>(deltaTicks / s_ticksPerMs);
  float pipelineMs = (totalCpuMs > s_lastHudDrawMs) ? (totalCpuMs - s_lastHudDrawMs) : 0.0f;
  s_renderStats.cpuRenderTimeMs = pipelineMs;
  s_gpuStats.frameTimeMs = pipelineMs;

  float budgetMs = (s_renderStats.targetFPS > 0.0f)
                       ? (1000.0f / s_renderStats.targetFPS)
                       : 16.67f;
  if (pipelineMs > budgetMs) {
    s_renderStats.missedFrames++;
  }

  // Detect bottlenecks using smoothed section timings
  SectionTimer *presentTimer = GetOrRegisterSection("Present");
  SectionTimer *transferTimer = GetOrRegisterSection("TransferVideoFrame");
  SectionTimer *tickTimer = GetOrRegisterSection("OnVideoStreamTick");

  float presentMs = presentTimer ? presentTimer->GetAvgMs(s_ticksPerMs) : 0.0f;
  float transferMs = transferTimer ? transferTimer->GetAvgMs(s_ticksPerMs) : 0.0f;
  float decodeMs = tickTimer ? tickTimer->GetAvgMs(s_ticksPerMs) : 0.0f;

  s_gpuStats.decodeLimited = (decodeMs > 5.0f || transferMs > 5.0f);
  s_gpuStats.presentationLimited = (presentMs > budgetMs * 0.65f && presentMs > 8.0f);
  s_gpuStats.saturated = (pipelineMs >= budgetMs && !s_gpuStats.decodeLimited &&
                          !s_gpuStats.presentationLimited);
  s_gpuStats.idle = (!s_gpuStats.decodeLimited && !s_gpuStats.presentationLimited &&
                     !s_gpuStats.saturated);

  // Periodic 5-second logging trigger
  if (GetMode() == ProfilerMode::OverlayAndLogging &&
      now.QuadPart - s_lastLogTicks >=
          static_cast<LONGLONG>(s_qpcFreq.QuadPart * 5)) {
    LogStatistics(false);
    s_lastLogTicks = now.QuadPart;
  }
}

void Profiler::BeginSectionImpl(const char *name) {
  if (s_stackDepth >= 8)
    return;
  SectionTimer *timer = GetOrRegisterSection(name);
  if (!timer)
    return;

  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  s_sectionStack[s_stackDepth].timer = timer;
  s_sectionStack[s_stackDepth].startTicks = now.QuadPart;
  s_stackDepth++;
}

void Profiler::EndSectionImpl(const char *name) {
  if (s_stackDepth <= 0)
    return;
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);

  s_stackDepth--;
  SectionStackItem &item = s_sectionStack[s_stackDepth];
  LONGLONG elapsed = now.QuadPart - item.startTicks;
  if (item.timer) {
    item.timer->RecordTicks(elapsed);
  }
}

// ----------------------------------------------------------------------------
// Recording Helpers
// ----------------------------------------------------------------------------
void Profiler::RecordPresentImpl(HRESULT hr, double durationMs) {
  if (SUCCEEDED(hr)) {
    s_renderStats.successfulPresent++;

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (s_fpsWindowStartTicks == 0) {
      s_fpsWindowStartTicks = now.QuadPart;
    }
    s_fpsWindowFrames++;
    LONGLONG windowElapsed = now.QuadPart - s_fpsWindowStartTicks;
    if (windowElapsed >= s_qpcFreq.QuadPart / 2) {
      s_renderStats.actualFPS =
          static_cast<float>(s_fpsWindowFrames) * static_cast<float>(s_qpcFreq.QuadPart) /
          static_cast<float>(windowElapsed);
      s_fpsWindowFrames = 0;
      s_fpsWindowStartTicks = now.QuadPart;
    }

    if (s_lastFramePresentTicks != 0 && now.QuadPart > s_lastFramePresentTicks) {
      LONGLONG deltaTicks = now.QuadPart - s_lastFramePresentTicks;
      float frameIntervalMs = static_cast<float>(deltaTicks / s_ticksPerMs);
      // Ignore long idle/pause gaps (>1.5s) from skewing frame-pacing stats
      if (frameIntervalMs < 1500.0f) {
        s_history60.Record(frameIntervalMs);
      }
    }
    s_lastFramePresentTicks = now.QuadPart;

    s_renderStats.avgFrameTimeMs = s_history60.GetAverage();
    if (s_renderStats.avgFrameTimeMs > 0.0f) {
      s_renderStats.averageFPS = 1000.0f / s_renderStats.avgFrameTimeMs;
      if (s_renderStats.actualFPS <= 0.0f) {
        s_renderStats.actualFPS = s_renderStats.averageFPS;
      }
    } else {
      s_renderStats.averageFPS = 0.0f;
    }
    s_renderStats.worstFrameTimeMs = s_history60.GetMax();
    s_renderStats.bestFrameTimeMs = s_history60.GetMin();
    s_history60.GetSortedPercentiles(0.95f, 0.99f, s_renderStats.p95FrameTimeMs,
                                     s_renderStats.p99FrameTimeMs);
  } else {
    s_renderStats.failedPresent++;
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
      s_deviceHealth.dxgiDeviceLostCount++;
    }
  }
  s_gpuStats.presentLatencyMs = static_cast<float>(durationMs);
}

void Profiler::RecordTransferImpl(HRESULT hr, double durationMs) {
  if (SUCCEEDED(hr)) {
    s_renderStats.successfulTransfer++;
  } else {
    s_renderStats.failedTransfer++;
  }
}

void Profiler::RecordEventImpl(const wchar_t *eventName) {
  if (wcscmp(eventName, L"DeviceLost") == 0) {
    s_deviceHealth.dxgiDeviceLostCount++;
  } else if (wcscmp(eventName, L"DeviceReset") == 0) {
    s_deviceHealth.dxgiResetCount++;
  } else if (wcscmp(eventName, L"Recover") == 0) {
    s_deviceHealth.recoveryCount++;
  } else if (wcscmp(eventName, L"Reload") == 0) {
    s_deviceHealth.reloadCount++;
  } else if (wcscmp(eventName, L"Resize") == 0) {
    s_deviceHealth.resizeCount++;
  } else if (wcscmp(eventName, L"DisplayChange") == 0) {
    s_deviceHealth.displayChangeCount++;
  } else if (wcscmp(eventName, L"MFError") == 0) {
    s_deviceHealth.mfErrorCount++;
  }
}

void Profiler::RecordVideoMetadataImpl(int w, int h, const wchar_t *codecStr,
                                       float fps) {
  s_videoStats.width = w;
  s_videoStats.height = h;
  s_videoStats.fps = fps;
  if (codecStr) {
    wcsncpy(s_videoStats.codec, codecStr,
            sizeof(s_videoStats.codec) / sizeof(wchar_t) - 1);
    s_videoStats.codec[sizeof(s_videoStats.codec) / sizeof(wchar_t) - 1] = L'\0';
  }
}

void Profiler::UpdateWindowsStateImpl(bool fullscreenPaused,
                                      bool batteryPaused, bool sessionPaused,
                                      bool hidden, bool onBattery,
                                      int targetFps, int refreshHz,
                                      int numMonitors, int screenW,
                                      int screenH) {
  s_winState.fullscreenPauseActive = fullscreenPaused;
  s_winState.batteryPauseActive = batteryPaused;
  s_winState.sessionPauseActive = sessionPaused;
  s_winState.wallpaperHidden = hidden;
  s_winState.batteryPct = onBattery ? 0 : -1;
  s_winState.refreshRate = refreshHz > 0 ? refreshHz : 60;
  s_winState.numMonitors = numMonitors > 0 ? numMonitors : 1;
  s_winState.screenWidth = screenW;
  s_winState.screenHeight = screenH;
  s_renderStats.targetFPS =
      static_cast<float>(targetFps > 0 ? targetFps : s_winState.refreshRate);
}

void Profiler::UpdateResourceStatsImpl(int textures, int swapChains,
                                       int mediaEngines, int videoSurfaces,
                                       int liveComObjects) {
  s_resourceStats.textures = textures;
  s_resourceStats.swapChains = swapChains;
  s_resourceStats.mediaEngines = mediaEngines;
  s_resourceStats.videoSurfaces = videoSurfaces;
  s_resourceStats.liveComObjects = liveComObjects;
}

// ----------------------------------------------------------------------------
// Internal System Metrics Collection
// ----------------------------------------------------------------------------
void Profiler::RecordCPU() {
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  double deltaWallSec =
      static_cast<double>(now.QuadPart - s_lastCPUCheckTicks) /
      static_cast<double>(s_qpcFreq.QuadPart);
  if (deltaWallSec <= 0.0)
    return;

  FILETIME ftCreation, ftExit, ftKernel, ftUser;
  if (GetProcessTimes(GetCurrentProcess(), &ftCreation, &ftExit, &ftKernel,
                      &ftUser)) {
    ULONGLONG curProcTime = FileTimeToULL(ftKernel, ftUser);
    ULONGLONG deltaProcTicks = curProcTime - s_lastProcessTime;
    s_lastProcessTime = curProcTime;

    double procSec = static_cast<double>(deltaProcTicks) * 1e-7;
    s_cpuStats.explorerProcessPct =
        static_cast<float>((procSec / deltaWallSec) / s_numProcessors * 100.0);
  }

  if (GetThreadTimes(GetCurrentThread(), &ftCreation, &ftExit, &ftKernel,
                     &ftUser)) {
    ULONGLONG curThreadTime = FileTimeToULL(ftKernel, ftUser);
    ULONGLONG deltaThreadTicks = curThreadTime - s_lastThreadTime;
    s_lastThreadTime = curThreadTime;

    double threadSec = static_cast<double>(deltaThreadTicks) * 1e-7;
    s_cpuStats.wallpaperThreadPct =
        static_cast<float>((threadSec / deltaWallSec) * 100.0);
  }

  s_cpuStats.averagePct = (s_cpuStats.averagePct * 0.9f) +
                          (s_cpuStats.explorerProcessPct * 0.1f);
  if (s_cpuStats.explorerProcessPct > s_cpuStats.peakPct) {
    s_cpuStats.peakPct = s_cpuStats.explorerProcessPct;
  }
}

void Profiler::RecordMemory() {
  PROCESS_MEMORY_COUNTERS pmc = {};
  if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
    UINT64 prevWorkingSet = s_memStats.workingSetBytes;
    s_memStats.workingSetBytes = pmc.WorkingSetSize;
    s_memStats.commitSizeBytes = pmc.PagefileUsage;
    s_memStats.peakWorkingSetBytes = pmc.PeakWorkingSetSize;
    s_memStats.peakCommitBytes = pmc.PeakPagefileUsage;

    if (pmc.WorkingSetSize > prevWorkingSet + 1024 * 1024) {
      s_memStats.continuousGrowthWarning = true;
    } else if (pmc.WorkingSetSize <= prevWorkingSet) {
      s_memStats.continuousGrowthWarning = false;
    }
  }

  if (s_dxgiAdapter3.Get()) {
    DXGI_QUERY_VIDEO_MEMORY_INFO localMem = {};
    if (SUCCEEDED(s_dxgiAdapter3->QueryVideoMemoryInfo(
            0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &localMem))) {
      s_gpuStats.dedicatedVRAMBytes = localMem.CurrentUsage;
    }
    DXGI_QUERY_VIDEO_MEMORY_INFO nonLocalMem = {};
    if (SUCCEEDED(s_dxgiAdapter3->QueryVideoMemoryInfo(
            0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &nonLocalMem))) {
      s_gpuStats.sharedGPUBytes = nonLocalMem.CurrentUsage;
    }
  }
}

// ----------------------------------------------------------------------------
// Overlay Rendering & Logging
// ----------------------------------------------------------------------------
void Profiler::DrawOverlay(HWND hwnd, ID3D11Texture2D *targetTexture) {
  if (!IsEnabled())
    return;

  LARGE_INTEGER hudStart = {};
  QueryPerformanceCounter(&hudStart);

  if (s_overlayCache.lastUpdateTicks == 0 ||
      (hudStart.QuadPart - s_overlayCache.lastUpdateTicks) >=
          static_cast<LONGLONG>(s_qpcFreq.QuadPart * 0.30)) {
    s_overlayCache.numLines = 0;

    auto AddRow = [&](const wchar_t *text, COLORREF clr,
                      const wchar_t *rightText = L"",
                      COLORREF rightClr = RGB(160, 175, 195),
                      OverlayCache::RowKind kind = OverlayCache::RowKind::Normal) {
      if (s_overlayCache.numLines < 24) {
        auto &row = s_overlayCache.lines[s_overlayCache.numLines++];
        wcsncpy(row.text, text, ARRAYSIZE(row.text) - 1);
        row.text[ARRAYSIZE(row.text) - 1] = L'\0';
        wcsncpy(row.rightText, rightText ? rightText : L"",
                ARRAYSIZE(row.rightText) - 1);
        row.rightText[ARRAYSIZE(row.rightText) - 1] = L'\0';
        row.color = clr;
        row.rightColor = rightClr;
        row.kind = kind;
      }
    };

    const COLORREF clrSection = RGB(115, 195, 255);
    const COLORREF clrText = RGB(224, 230, 240);
    const COLORREF clrMuted = RGB(138, 154, 178);
    const COLORREF clrGood = RGB(90, 235, 130);
    const COLORREF clrWarn = RGB(255, 205, 70);
    const COLORREF clrCrit = RGB(255, 95, 95);

    SectionTimer *presentTimer = GetOrRegisterSection("Present");
    SectionTimer *transferTimer = GetOrRegisterSection("TransferVideoFrame");
    SectionTimer *decodeTimer = GetOrRegisterSection("OnVideoStreamTick");
    SectionTimer *occlusionTimer = GetOrRegisterSection("OcclusionCheck");

    float presentAvg = presentTimer ? presentTimer->GetAvgMs(s_ticksPerMs) : 0.0f;
    float presentMax = presentTimer ? presentTimer->GetMaxMs(s_ticksPerMs) : 0.0f;
    float transferAvg = transferTimer ? transferTimer->GetAvgMs(s_ticksPerMs) : 0.0f;
    float transferMax = transferTimer ? transferTimer->GetMaxMs(s_ticksPerMs) : 0.0f;
    float decodeAvg = decodeTimer ? decodeTimer->GetAvgMs(s_ticksPerMs) : 0.0f;
    float decodeMax = decodeTimer ? decodeTimer->GetMaxMs(s_ticksPerMs) : 0.0f;
    float occAvg = occlusionTimer ? occlusionTimer->GetAvgMs(s_ticksPerMs) : 0.0f;
    float occMax = occlusionTimer ? occlusionTimer->GetMaxMs(s_ticksPerMs) : 0.0f;

    float targetFps = s_renderStats.targetFPS > 0.0f ? s_renderStats.targetFPS : 60.0f;
    float budgetMs = 1000.0f / targetFps;
    float pipelineMs = s_renderStats.cpuRenderTimeMs;
    float budgetRatio = (budgetMs > 0.0f) ? (pipelineMs / budgetMs) : 0.0f;

    // Determine overall status pill
    if (s_winState.sessionPauseActive || s_winState.fullscreenPauseActive ||
        s_winState.batteryPauseActive || s_winState.wallpaperHidden) {
      wcscpy(s_overlayCache.statusBadge, L"\x25CF PAUSED");
      s_overlayCache.statusColor = clrMuted;
    } else if (s_gpuStats.decodeLimited) {
      wcscpy(s_overlayCache.statusBadge, L"\x25CF DECODE BOUND");
      s_overlayCache.statusColor = clrWarn;
    } else if (s_gpuStats.presentationLimited) {
      wcscpy(s_overlayCache.statusBadge, L"\x25CF DWM SYNC");
      s_overlayCache.statusColor = clrWarn;
    } else if (s_gpuStats.saturated) {
      wcscpy(s_overlayCache.statusBadge, L"\x25CF OVER BUDGET");
      s_overlayCache.statusColor = clrCrit;
    } else {
      wcscpy(s_overlayCache.statusBadge, L"\x25CF OPTIMAL");
      s_overlayCache.statusColor = clrGood;
    }

    wchar_t lBuf[128];
    wchar_t rBuf[48];
    wchar_t barBuf[16];

    // Section 1: Playback & Timing
    AddRow(L"PLAYBACK & TIMING", clrSection, L"", clrMuted, OverlayCache::RowKind::Section);

    float vidFps = s_renderStats.actualFPS > 0.0f ? s_renderStats.actualFPS : s_renderStats.averageFPS;
    _snwprintf(lBuf, 127, L"Video FPS    : %5.1f fps", vidFps);
    _snwprintf(rBuf, 47, L"Loop %4.1f / %.0f Hz", s_renderStats.tickRate, targetFps);
    AddRow(lBuf, clrText, rBuf, clrMuted);

    COLORREF ftClr = (s_renderStats.p95FrameTimeMs <= 45.0f) ? clrGood : clrWarn;
    _snwprintf(lBuf, 127, L"Frame Pace   : %5.1f ms avg", s_renderStats.avgFrameTimeMs);
    _snwprintf(rBuf, 47, L"P95 %.1f | P99 %.1f", s_renderStats.p95FrameTimeMs, s_renderStats.p99FrameTimeMs);
    AddRow(lBuf, clrText, rBuf, ftClr);

    FormatBudgetBar(budgetRatio, barBuf, ARRAYSIZE(barBuf));
    COLORREF pipeClr = (budgetRatio <= 0.50f) ? clrGood : ((budgetRatio <= 0.90f) ? clrWarn : clrCrit);
    _snwprintf(lBuf, 127, L"Pipeline     : %5.2f / %.1f ms", pipelineMs, budgetMs);
    _snwprintf(rBuf, 47, L"%s %3.0f%%", barBuf, budgetRatio * 100.0f);
    AddRow(lBuf, clrText, rBuf, pipeClr);

    COLORREF cpuClr = (s_cpuStats.explorerProcessPct <= 2.5f)
                          ? clrGood
                          : ((s_cpuStats.explorerProcessPct <= 5.5f) ? clrWarn : clrCrit);
    _snwprintf(lBuf, 127, L"Explorer CPU : %5.2f %%", s_cpuStats.explorerProcessPct);
    _snwprintf(rBuf, 47, L"Thread %.2f %%", s_cpuStats.wallpaperThreadPct);
    AddRow(lBuf, clrText, rBuf, cpuClr);

    // Section 2: Stage Breakdown
    AddRow(L"PIPELINE STAGES", clrSection, L"AVG  /  PEAK", clrMuted, OverlayCache::RowKind::Section);

    _snwprintf(lBuf, 127, L"Decode       : %5.2f / %5.2f ms", decodeAvg, decodeMax);
    _snwprintf(rBuf, 47, L"Transfer %4.2f / %4.2f", transferAvg, transferMax);
    AddRow(lBuf, clrText, rBuf, clrText);

    _snwprintf(lBuf, 127, L"Present      : %5.2f / %5.2f ms", presentAvg, presentMax);
    _snwprintf(rBuf, 47, L"Occl %4.2f / %4.2f", occAvg, occMax);
    AddRow(lBuf, clrText, rBuf, clrText);

    // Section 3: Memory & System
    AddRow(L"MEMORY & SYSTEM", clrSection, L"", clrMuted, OverlayCache::RowKind::Section);

    UINT64 dedMB = s_gpuStats.dedicatedVRAMBytes / (1024 * 1024);
    UINT64 shMB = s_gpuStats.sharedGPUBytes / (1024 * 1024);
    _snwprintf(lBuf, 127, L"GPU VRAM     : %llu MB Ded", dedMB);
    _snwprintf(rBuf, 47, L"%llu MB Shared", shMB);
    AddRow(lBuf, clrText, rBuf, clrMuted);

    UINT64 wsMB = s_memStats.workingSetBytes / (1024 * 1024);
    UINT64 commitMB = s_memStats.commitSizeBytes / (1024 * 1024);
    COLORREF memClr = (wsMB <= 180) ? clrGood : ((wsMB <= 320) ? clrWarn : clrCrit);
    _snwprintf(lBuf, 127, L"Explorer RAM : %llu MB WS", wsMB);
    _snwprintf(rBuf, 47, L"%llu MB Commit", commitMB);
    AddRow(lBuf, clrText, rBuf, memClr);

    _snwprintf(lBuf, 127, L"Source       : %dx%d", s_videoStats.width, s_videoStats.height);
    _snwprintf(rBuf, 47, L"%s | %d Disp @ %dHz",
               s_videoStats.codec, s_winState.numMonitors, s_winState.refreshRate);
    AddRow(lBuf, clrText, rBuf, clrMuted);

    const wchar_t *stateStr = L"Active";
    if (s_winState.sessionPauseActive)
      stateStr = L"Paused (Lock)";
    else if (s_winState.fullscreenPauseActive)
      stateStr = L"Paused (Occluded)";
    else if (s_winState.batteryPauseActive)
      stateStr = L"Paused (Battery)";
    UINT32 totalErr = s_deviceHealth.mfErrorCount + s_deviceHealth.dxgiDeviceLostCount;
    COLORREF healthClr = (totalErr == 0 && s_renderStats.missedFrames == 0) ? clrGood : clrWarn;
    _snwprintf(lBuf, 127, L"Health       : %s (%s)", stateStr,
               s_winState.batteryPct < 0 ? L"AC" : L"Battery");
    _snwprintf(rBuf, 47, L"Late:%llu Rec:%u Err:%u",
               s_renderStats.missedFrames, s_deviceHealth.recoveryCount, totalErr);
    AddRow(lBuf, clrText, rBuf, healthClr);

    AddRow(L"Ctrl+Alt+G Pick  \x2022  \x2190/\x2192 Cycle  \x2022  H Hide  \x2022  D HUD",
           clrMuted, L"", clrMuted, OverlayCache::RowKind::Spacer);

    s_overlayCache.lastUpdateTicks = hudStart.QuadPart;
  }

  HDC hdc = nullptr;
  ComPtr<IDXGISurface1> dxgiSurface;
  bool usingDxgiSurface = false;
  bool usingOffscreenOverlayTexture = false;
  UINT texW = 1920;
  UINT texH = 1080;

  if (targetTexture) {
    D3D11_TEXTURE2D_DESC tDesc = {};
    targetTexture->GetDesc(&tDesc);
    texW = tDesc.Width;
    texH = tDesc.Height;
  }

  if (targetTexture &&
      SUCCEEDED(targetTexture->QueryInterface(__uuidof(IDXGISurface1),
                                              (void **)&dxgiSurface))) {
    if (SUCCEEDED(dxgiSurface->GetDC(FALSE, &hdc))) {
      usingDxgiSurface = true;
    }
  }

  if (!hdc && targetTexture) {
    if (!s_d3dDevice.Get()) {
      targetTexture->GetDevice(&s_d3dDevice);
      if (s_d3dDevice.Get()) {
        s_d3dDevice->GetImmediateContext(&s_d3dContext);
      }
    }
    if (s_d3dDevice.Get() && s_d3dContext.Get()) {
      D3D11_TEXTURE2D_DESC desc = {};
      targetTexture->GetDesc(&desc);

      D3D11_TEXTURE2D_DESC curDesc = {};
      if (s_overlayTexture.Get()) {
        s_overlayTexture->GetDesc(&curDesc);
      }
      if (!s_overlayTexture.Get() || curDesc.Width != desc.Width ||
          curDesc.Height != desc.Height) {
        s_overlayTexture.Reset();
        D3D11_TEXTURE2D_DESC overDesc = desc;
        overDesc.MipLevels = 1;
        overDesc.ArraySize = 1;
        overDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        overDesc.MiscFlags = D3D11_RESOURCE_MISC_GDI_COMPATIBLE;
        overDesc.Usage = D3D11_USAGE_DEFAULT;
        s_d3dDevice->CreateTexture2D(&overDesc, nullptr, &s_overlayTexture);
      }

      if (s_overlayTexture.Get()) {
        s_d3dContext->CopyResource(s_overlayTexture.Get(), targetTexture);
        if (SUCCEEDED(s_overlayTexture->QueryInterface(__uuidof(IDXGISurface1),
                                                       (void **)&dxgiSurface))) {
          if (SUCCEEDED(dxgiSurface->GetDC(FALSE, &hdc))) {
            usingDxgiSurface = true;
            usingOffscreenOverlayTexture = true;
          }
        }
      }
    }
  }

  if (!hdc && hwnd) {
    hdc = GetDC(hwnd);
  }

  if (hdc) {
    if (!s_overlayCache.hFontRegular) {
      s_overlayCache.hFontRegular = CreateFontW(
          14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
          FIXED_PITCH | FF_MODERN, L"Consolas");
    }
    if (!s_overlayCache.hFontBold) {
      s_overlayCache.hFontBold = CreateFontW(
          14, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
          FIXED_PITCH | FF_MODERN, L"Consolas");
    }

    int cardW = 510;
    if (texW > 64 && static_cast<int>(texW) - 32 < cardW) {
      cardW = static_cast<int>(texW) - 32;
    }
    int cardX = 16;
    if (s_winState.numMonitors > 1) {
      int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
      int candidateX = -vx + 16;
      if (candidateX >= 16 && candidateX + cardW + 16 <= static_cast<int>(texW)) {
        cardX = candidateX;
      }
    }
    int cardY = 16;
    if (s_winState.numMonitors > 1) {
      int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
      int candidateY = -vy + 16;
      if (candidateY >= 16 && candidateY + 340 <= static_cast<int>(texH)) {
        cardY = candidateY;
      }
    }

    const int padX = 14;
    const int headerH = 30;
    const int rowH = 18;
    const int sectionPadTop = 6;
    int contentH = headerH + 8;
    for (int i = 0; i < s_overlayCache.numLines; ++i) {
      if (s_overlayCache.lines[i].kind == OverlayCache::RowKind::Section) {
        contentH += sectionPadTop + rowH + 3;
      } else if (s_overlayCache.lines[i].kind == OverlayCache::RowKind::Spacer) {
        contentH += 8 + rowH;
      } else {
        contentH += rowH;
      }
    }
    int cardH = contentH + 10;

    RECT cardRect = {cardX, cardY, cardX + cardW, cardY + cardH};
    HBRUSH bgBrush = CreateSolidBrush(RGB(14, 17, 24));
    FillRect(hdc, &cardRect, bgBrush);
    DeleteObject(bgBrush);

    RECT headerRect = {cardX + 1, cardY + 1, cardX + cardW - 1, cardY + headerH};
    HBRUSH hdrBrush = CreateSolidBrush(RGB(22, 30, 44));
    FillRect(hdc, &headerRect, hdrBrush);
    DeleteObject(hdrBrush);

    RECT accentRect = {cardX + 1, cardY + 1, cardX + cardW - 1, cardY + 3};
    HBRUSH accentBrush = CreateSolidBrush(RGB(72, 175, 255));
    FillRect(hdc, &accentRect, accentBrush);
    DeleteObject(accentBrush);

    HBRUSH borderBrush = CreateSolidBrush(RGB(56, 78, 108));
    FrameRect(hdc, &cardRect, borderBrush);
    DeleteObject(borderBrush);

    HPEN divPen = CreatePen(PS_SOLID, 1, RGB(42, 54, 72));
    HGDIOBJ oldPen = SelectObject(hdc, divPen);
    HFONT hOldFont = (HFONT)SelectObject(hdc, s_overlayCache.hFontBold);
    SetBkMode(hdc, TRANSPARENT);

    // Header title & status pill
    RECT titleRc = {cardX + padX, cardY + 4, cardX + cardW - padX, cardY + headerH};
    SetTextColor(hdc, RGB(235, 242, 255));
    DrawTextW(hdc, L"LIVE WALLPAPER PROFILER", -1, &titleRc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP | DT_NOPREFIX);
    SetTextColor(hdc, s_overlayCache.statusColor);
    DrawTextW(hdc, s_overlayCache.statusBadge, -1, &titleRc,
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP | DT_NOPREFIX);

    int y = cardY + headerH + 8;
    for (int i = 0; i < s_overlayCache.numLines; ++i) {
      const auto &row = s_overlayCache.lines[i];
      if (row.kind == OverlayCache::RowKind::Section) {
        y += sectionPadTop;
        MoveToEx(hdc, cardX + padX, y - 2, nullptr);
        LineTo(hdc, cardX + cardW - padX, y - 2);
        SelectObject(hdc, s_overlayCache.hFontBold);
      } else if (row.kind == OverlayCache::RowKind::Spacer) {
        y += 8;
        MoveToEx(hdc, cardX + padX, y - 3, nullptr);
        LineTo(hdc, cardX + cardW - padX, y - 3);
        SelectObject(hdc, s_overlayCache.hFontRegular);
      } else {
        SelectObject(hdc, s_overlayCache.hFontRegular);
      }

      RECT rcRow = {cardX + padX, y, cardX + cardW - padX, y + rowH};
      SetTextColor(hdc, row.color);
      DrawTextW(hdc, row.text, -1, &rcRow,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP | DT_NOPREFIX);
      if (row.rightText[0] != L'\0') {
        SetTextColor(hdc, row.rightColor);
        DrawTextW(hdc, row.rightText, -1, &rcRow,
                  DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP | DT_NOPREFIX);
      }
      y += rowH + (row.kind == OverlayCache::RowKind::Section ? 3 : 0);
    }

    SelectObject(hdc, hOldFont);
    SelectObject(hdc, oldPen);
    DeleteObject(divPen);

    if (usingDxgiSurface && dxgiSurface.Get()) {
      dxgiSurface->ReleaseDC(nullptr);
    } else if (hwnd) {
      ReleaseDC(hwnd, hdc);
    }

    if (usingOffscreenOverlayTexture && s_overlayTexture.Get() && s_d3dContext.Get() && targetTexture) {
      s_d3dContext->CopyResource(targetTexture, s_overlayTexture.Get());
    }
  }

  LARGE_INTEGER hudEnd = {};
  QueryPerformanceCounter(&hudEnd);
  if (s_ticksPerMs > 0.0) {
    s_lastHudDrawMs = static_cast<float>((hudEnd.QuadPart - hudStart.QuadPart) / s_ticksPerMs);
  }
}

void Profiler::LogStatistics(bool force) {
  if (!force && GetMode() != ProfilerMode::OverlayAndLogging)
    return;

  const wchar_t *cpuStatus =
      s_cpuStats.explorerProcessPct < 1.0f
          ? L"Excellent"
          : (s_cpuStats.explorerProcessPct < 3.0f
                 ? L"Good"
                 : (s_cpuStats.explorerProcessPct < 5.0f ? L"Warning"
                                                         : L"Poor/Alert"));
  const wchar_t *frameStatus =
      s_renderStats.cpuRenderTimeMs < 4.0f
          ? L"Excellent"
          : (s_renderStats.cpuRenderTimeMs < 10.0f
                 ? L"Good"
                 : (s_renderStats.cpuRenderTimeMs < 16.67f ? L"Warning"
                                                           : L"Poor/Alert"));
  const wchar_t *memStatus =
      (s_memStats.workingSetBytes / (1024 * 1024)) < 120
          ? L"Excellent"
          : ((s_memStats.workingSetBytes / (1024 * 1024)) < 200
                 ? L"Good"
                 : ((s_memStats.workingSetBytes / (1024 * 1024)) < 350
                        ? L"Warning"
                        : L"Poor/Alert"));

  float minFps = (s_history60.GetMax() > 0.0f) ? (1000.0f / s_history60.GetMax()) : 0.0f;
  float maxFps = (s_history60.GetMin() > 0.0f) ? (1000.0f / s_history60.GetMin()) : 0.0f;

  Wh_Log(L"=== [PERFORMANCE PROFILER 5-SECOND SUMMARY] ===");
  Wh_Log(L"FPS: Live %.1f | Avg %.1f | Min %.1f | Max %.1f | Target %.0f",
         s_renderStats.actualFPS, s_renderStats.averageFPS, minFps, maxFps,
         s_renderStats.targetFPS);
  Wh_Log(L"Pipeline: %.2f ms [%s] | Frame Pace Avg %.2f ms (P95 %.2f | P99 %.2f)",
         s_renderStats.cpuRenderTimeMs, frameStatus,
         s_renderStats.avgFrameTimeMs, s_renderStats.p95FrameTimeMs,
         s_renderStats.p99FrameTimeMs);
  Wh_Log(L"CPU Utilization: Explorer %.2f %% [%s] | Wallpaper Thread %.2f %% | "
         L"Peak %.2f %%",
         s_cpuStats.explorerProcessPct, cpuStatus,
         s_cpuStats.wallpaperThreadPct, s_cpuStats.peakPct);
  Wh_Log(
      L"Memory: Explorer WS %llu MB [%s] | Commit %llu MB | Dedicated VRAM "
      L"%llu MB | Shared GPU %llu MB",
      s_memStats.workingSetBytes / (1024 * 1024), memStatus,
      s_memStats.commitSizeBytes / (1024 * 1024),
      s_gpuStats.dedicatedVRAMBytes / (1024 * 1024),
      s_gpuStats.sharedGPUBytes / (1024 * 1024));
  Wh_Log(
      L"Health & Errors: Device Lost %u | Resets %u | MF Errors %u | Reloads "
      L"%u | Over-budget %llu",
      s_deviceHealth.dxgiDeviceLostCount, s_deviceHealth.dxgiResetCount,
      s_deviceHealth.mfErrorCount, s_deviceHealth.reloadCount,
      s_renderStats.missedFrames);

  if (s_renderStats.cpuRenderTimeMs > 16.67f) {
    Wh_Log(L"[ALERT] Pipeline time exceeds 16.67 ms budget (%.2f ms)!",
           s_renderStats.cpuRenderTimeMs);
  }
  if (s_cpuStats.explorerProcessPct > 5.0f) {
    Wh_Log(L"[ALERT] Explorer CPU utilization exceeds 5.0 %% (%.2f %%)!",
           s_cpuStats.explorerProcessPct);
  }
  if (s_memStats.continuousGrowthWarning) {
    Wh_Log(L"[ALERT] Continuous memory growth detected! Check for resource "
           L"leaks.");
  }
  if (s_deviceHealth.dxgiDeviceLostCount > 0) {
    Wh_Log(L"[ALERT] DXGI device loss events occurred (%u total).",
           s_deviceHealth.dxgiDeviceLostCount);
  }
  Wh_Log(L"===============================================");
}
