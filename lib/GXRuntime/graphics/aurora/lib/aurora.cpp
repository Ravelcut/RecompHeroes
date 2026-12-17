#include <aurora/aurora.h>

#ifdef AURORA_ENABLE_GX
#include "gfx/common.hpp"
#include "gfx/render_worker.hpp"
#include "gx/fifo.hpp"
#include "imgui.hpp"
#include <imgui.h>
#include <cstdio>
#include <cstdlib>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "webgpu/gpu.hpp"
#include "webgpu/gpu_prof.hpp"
#include <webgpu/webgpu_cpp.h>
#endif

#ifdef AURORA_ENABLE_RMLUI
#include "rmlui.hpp"
#endif

#include "input.hpp"
#include "internal.hpp"
#include "window.hpp"

#include <SDL3/SDL_filesystem.h>
#include <magic_enum.hpp>

#include "system_info.hpp"
#include "tracy/Tracy.hpp"

// Recomp options menu bridge (filled by the game runtime).
#include "pc_menu.hpp"
static const AuroraRecompMenu* g_recompMenu = nullptr;
extern "C" void aurora_set_recomp_menu(const AuroraRecompMenu* menu) { g_recompMenu = menu; }
// Drop profiler (runtime perf.cpp): every present to the screen, from the thread that submits it.
extern "C" {
void (*aurora_present_perf_hook)(double submit_ms, double present_ms, double gpu_ms) = nullptr;
}

namespace aurora {

// Frame burst capture for automated testing: SH_BURST_DIR=<dir>, SH_BURST="start_s:count[:every],..."
// copies the presented game image (no overlay) of those frames into readback buffers on the GPU,
// maps them asynchronously and a low-priority worker dumps them raw (f<frame>.raw: 24-byte header
// "SHFR", width, height, stride, bgra, elapsed microseconds; then rows), so the game never waits.
// tools/burst2png.py converts them.
#ifdef _WIN32
extern "C" __declspec(dllimport) int __stdcall SetThreadPriority(void*, int);
extern "C" __declspec(dllimport) void* __stdcall GetCurrentThread();
#endif
namespace burst {
struct Window {
  double start;
  int count, every, taken;
};
struct Slot {
  wgpu::Buffer buffer;
  uint32_t width = 0, height = 0, stride = 0;
  uint64_t frame = 0;
  uint64_t micros = 0;
  bool bgra = true;
  bool burst = false;  // dump to the burst directory
  void (*grab)(void*, uint32_t, uint32_t, const uint8_t*) = nullptr;  // on-demand RGBA grab
  void* grab_user = nullptr;
  std::atomic<int> state{0};  // 0 free, 1 copied (map after submit), 2 mapping
};
// On-demand grab of the next presented game image (aurora_capture_next_frame).
std::mutex g_grabMutex;
void (*g_grab)(void*, uint32_t, uint32_t, const uint8_t*) = nullptr;
void* g_grabUser = nullptr;
struct Job {
  std::vector<uint8_t> pixels;
  uint32_t width, height, stride;
  uint64_t frame;
  uint64_t micros;
  bool bgra;
};
std::string g_dir;
std::vector<Window> g_windows;
std::array<Slot, 16> g_slots;
std::chrono::steady_clock::time_point g_start;
uint64_t g_frame = 0;
uint32_t g_dropped = 0;
bool g_init = false, g_enabled = false;
std::mutex g_jobMutex;
std::condition_variable g_jobCv;
std::deque<Job> g_jobs;

void writer() {
#ifdef _WIN32
  SetThreadPriority(GetCurrentThread(), -2 /* THREAD_PRIORITY_LOWEST */);
#endif
  for (;;) {
    Job job;
    {
      std::unique_lock lk{g_jobMutex};
      g_jobCv.wait(lk, [] { return !g_jobs.empty(); });
      job = std::move(g_jobs.front());
      g_jobs.pop_front();
    }
    char path[1024];
    std::snprintf(path, sizeof path, "%s/f%06llu.raw", g_dir.c_str(), (unsigned long long)job.frame);
    FILE* f = std::fopen(path, "wb");
    if (f == nullptr)
      continue;
    const uint32_t hdr[6] = {0x52464853u /* SHFR */, job.width, job.height, job.stride, job.bgra ? 1u : 0u,
                             (uint32_t)job.micros};
    std::fwrite(hdr, 1, sizeof hdr, f);
    std::fwrite(job.pixels.data(), 1, job.pixels.size(), f);
    std::fclose(f);
  }
}

void init() {
  g_init = true;
  g_start = std::chrono::steady_clock::now();
  const char* dir = std::getenv("SH_BURST_DIR");
  const char* spec = std::getenv("SH_BURST");
  if (dir == nullptr || spec == nullptr)
    return;
  g_dir = dir;
  std::string s = spec;
  size_t pos = 0;
  while (pos < s.size()) {
    size_t end = s.find(',', pos);
    if (end == std::string::npos)
      end = s.size();
    Window w{0.0, 1, 1, 0};
    std::sscanf(s.substr(pos, end - pos).c_str(), "%lf:%d:%d", &w.start, &w.count, &w.every);
    w.every = std::max(w.every, 1);
    g_windows.push_back(w);
    pos = end + 1;
  }
  g_enabled = !g_windows.empty();
  g_start = std::chrono::steady_clock::now();
  if (g_enabled)
    std::thread(writer).detach();
}

// SH_BURST_UI: burst frames come from the final surface (overlay included); grabs stay overlay-free.
bool ui_mode() {
  static const bool on = std::getenv("SH_BURST_UI") != nullptr;
  return on;
}

// Called inside the frame's command encoder. want_burst/want_grab select which consumers this
// copy may serve (the overlay-free source serves grabs, the final surface serves SH_BURST_UI).
void maybe_copy_tex(const wgpu::CommandEncoder& encoder, const wgpu::Texture& tex, uint32_t w, uint32_t h,
                    wgpu::TextureFormat format, bool want_burst, bool want_grab) {
  if (!g_init)
    init();
  void (*grab)(void*, uint32_t, uint32_t, const uint8_t*) = nullptr;
  void* grab_user = nullptr;
  if (want_grab) {
    std::lock_guard lk{g_grabMutex};
    grab = g_grab;
    grab_user = g_grabUser;
  }
  if ((!g_enabled || !want_burst) && grab == nullptr)
    return;
  const uint64_t frame = want_burst ? g_frame++ : g_frame;
  const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
  bool take = false;
  if (g_enabled && want_burst) {
    Window* win = nullptr;
    for (Window& w : g_windows)
      if (t >= w.start && w.taken < w.count * w.every) {
        win = &w;
        break;
      }
    if (win != nullptr) {
      take = win->taken % win->every == 0;
      ++win->taken;
    }
  }
  if (!take && grab == nullptr)
    return;
  Slot* slot = nullptr;
  for (Slot& sl : g_slots)
    if (sl.state.load() == 0) {
      slot = &sl;
      break;
    }
  if (slot == nullptr) {
    ++g_dropped;  // all buffers in flight: skip rather than stall
    return;
  }
  slot->burst = take;
  slot->grab = grab;
  slot->grab_user = grab_user;
  if (grab != nullptr) {
    std::lock_guard lk{g_grabMutex};
    if (g_grab == grab && g_grabUser == grab_user)
      g_grab = nullptr, g_grabUser = nullptr;
  }
  const uint32_t stride = (w * 4 + 255u) & ~255u;
  if (!slot->buffer || slot->width != w || slot->height != h) {
    const wgpu::BufferDescriptor desc{
        .label = "Burst capture readback",
        .usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::MapRead,
        .size = uint64_t(stride) * h,
    };
    slot->buffer = webgpu::g_device.CreateBuffer(&desc);
  }
  slot->width = w;
  slot->height = h;
  slot->stride = stride;
  slot->frame = frame;
  slot->micros = (uint64_t)(t * 1e6);
  slot->bgra = format == wgpu::TextureFormat::BGRA8Unorm || format == wgpu::TextureFormat::BGRA8UnormSrgb;
  const wgpu::TexelCopyTextureInfo from{.texture = tex};
  const wgpu::TexelCopyBufferInfo to{.layout = {.offset = 0, .bytesPerRow = stride, .rowsPerImage = h},
                                     .buffer = slot->buffer};
  const wgpu::Extent3D size{w, h, 1};
  encoder.CopyTextureToBuffer(&from, &to, &size);
  slot->state = 1;
}

void maybe_copy(const wgpu::CommandEncoder& encoder, const webgpu::TextureWithSampler& src) {
  maybe_copy_tex(encoder, src.texture, src.size.width, src.size.height, src.format, !ui_mode(), true);
}

void after_submit() {
  for (Slot& sl : g_slots) {
    if (sl.state.load() != 1)
      continue;
    sl.state = 2;
    Slot* p = &sl;
    sl.buffer.MapAsync(wgpu::MapMode::Read, 0, uint64_t(sl.stride) * sl.height, wgpu::CallbackMode::AllowSpontaneous,
                       [p](wgpu::MapAsyncStatus status, wgpu::StringView) {
                         if (status == wgpu::MapAsyncStatus::Success) {
                           const auto* data = static_cast<const uint8_t*>(
                               p->buffer.GetConstMappedRange(0, uint64_t(p->stride) * p->height));
                           if (p->grab != nullptr) {
                             // Tight RGBA8 copy for the on-demand grab.
                             std::vector<uint8_t> rgba(size_t(p->width) * p->height * 4u);
                             for (uint32_t y = 0; y < p->height; ++y) {
                               const uint8_t* s = data + size_t(y) * p->stride;
                               uint8_t* d = rgba.data() + size_t(y) * p->width * 4u;
                               for (uint32_t x = 0; x < p->width; ++x, s += 4, d += 4) {
                                 d[0] = p->bgra ? s[2] : s[0];
                                 d[1] = s[1];
                                 d[2] = p->bgra ? s[0] : s[2];
                                 d[3] = 255;
                               }
                             }
                             p->grab(p->grab_user, p->width, p->height, rgba.data());
                             p->grab = nullptr;
                           }
                           if (p->burst) {
                             Job job{std::vector<uint8_t>(data, data + size_t(p->stride) * p->height), p->width,
                                     p->height, p->stride, p->frame, p->micros, p->bgra};
                             {
                               std::lock_guard lk{g_jobMutex};
                               g_jobs.push_back(std::move(job));
                             }
                             g_jobCv.notify_one();
                           }
                           p->buffer.Unmap();
                         }
                         p->state = 0;
                       });
  }
}
} // namespace burst
// SH_INTERP_JLOG: index of the next burst frame, to find a logged event in a burst capture.
extern "C" unsigned long long aurora_burst_frame() { return burst::g_frame; }
// Seconds since the first presented frame (the SH_BURST clock; -1 before it). Test hooks.
extern "C" double aurora_burst_elapsed() {
  if (!burst::g_init)
    return -1.0;
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - burst::g_start).count();
}
} // namespace aurora

// Grab the next presented game image (no overlay) as tight RGBA8. The callback runs later on a
// GPU callback thread; it must copy what it needs. A new request replaces a pending one.
extern "C" void aurora_capture_next_frame(void (*cb)(void* user, uint32_t w, uint32_t h, const uint8_t* rgba),
                                          void* user) {
  std::lock_guard lk{aurora::burst::g_grabMutex};
  aurora::burst::g_grab = cb;
  aurora::burst::g_grabUser = user;
}
extern "C" bool aurora_capture_pending() {
  std::lock_guard lk{aurora::burst::g_grabMutex};
  return aurora::burst::g_grab != nullptr;
}

namespace aurora {
AuroraConfig g_config;
uint32_t g_sdlCustomEventsStart;
char g_gameName[4];

namespace {
Module Log("aurora");
// The menu runs where frames are drawn: with frame interpolation that is the present thread, and a
// window call from there would wait on the window thread. Off the window thread a full screen change
// is applied at its next event poll (update).
std::thread::id g_windowThread;
std::atomic<int> g_fullscreenReq{-1};

#ifdef AURORA_ENABLE_GX
// GPU
using webgpu::g_device;
using webgpu::g_queue;
using webgpu::g_surface;

uint32_t clamp_scissor_coord(double value, uint32_t maximum) noexcept {
  if (!std::isfinite(value)) {
    return 0;
  }
  return static_cast<uint32_t>(std::clamp(value, 0.0, static_cast<double>(maximum)));
}

void set_present_viewport(const wgpu::RenderPassEncoder& pass, const gfx::Viewport& viewport, uint32_t surfaceWidth,
                          uint32_t surfaceHeight) noexcept {
  pass.SetViewport(viewport.left, viewport.top, viewport.width, viewport.height, viewport.znear, viewport.zfar);
  const auto scissorX = clamp_scissor_coord(std::floor(viewport.left), surfaceWidth);
  const auto scissorY = clamp_scissor_coord(std::floor(viewport.top), surfaceHeight);
  const auto scissorRight = clamp_scissor_coord(std::ceil(viewport.left + viewport.width), surfaceWidth);
  const auto scissorBottom = clamp_scissor_coord(std::ceil(viewport.top + viewport.height), surfaceHeight);
  pass.SetScissorRect(scissorX, scissorY, scissorRight - scissorX, scissorBottom - scissorY);
}
#endif

#ifdef AURORA_ENABLE_GX
constexpr std::array PreferredBackendOrder{
#ifdef ENABLE_BACKEND_WEBGPU
    BACKEND_WEBGPU,
#endif
#ifdef DAWN_ENABLE_BACKEND_D3D12
    BACKEND_D3D12,
#endif
#ifdef DAWN_ENABLE_BACKEND_METAL
    BACKEND_METAL,
#endif
#ifdef DAWN_ENABLE_BACKEND_VULKAN
    BACKEND_VULKAN,
#endif
#ifdef DAWN_ENABLE_BACKEND_D3D11
    BACKEND_D3D11,
#endif
// #ifdef DAWN_ENABLE_BACKEND_DESKTOP_GL
//     BACKEND_OPENGL,
// #endif
#ifdef DAWN_ENABLE_BACKEND_OPENGLES
    BACKEND_OPENGLES,
#endif
#ifdef DAWN_ENABLE_BACKEND_NULL
    BACKEND_NULL,
#endif
};
#else
constexpr std::array<AuroraBackend, 0> PreferredBackendOrder{};
#endif

bool g_initialFrame = false;
bool g_fpsOverlay = false;
float g_sideBars = 0.f;  // black bars, fraction of the window width per side (videos in 4:3)
// Boot-logo draws (gxcore g_logo_draw_count): a frame that drew one gets the 4:3 side bars at once;
// g_sideBars comes from the game thread a few frames late (white EFB clear beside the first logo
// frames when the logos come back from the main menu).
const volatile std::uint32_t* g_logoCounter = nullptr;
// Frame interpolation (aurora_light_present): an in-between present skips the ImGui frame when the
// last one drew nothing (menu closed, no counter or bars). Its new_frame (SDL window and mouse queries
// from this thread) and render cost about 0.2 ms a present on slow cores, 3 of every 4 presents at
// 240. Keys still reach ImGui at the next game frame's first present (1/60 s). SH_IMGUI_EVERY=1: off.
bool g_lightPresent = false;
bool g_imguiSkipped = false;
int g_imguiLastVerts = -1;

AuroraInfo initialize(int argc, char* argv[], const AuroraConfig& config) noexcept {
  g_windowThread = std::this_thread::get_id();
  g_config = config;
  Log.info("Aurora initializing");
  log_system_information();
  if (g_config.appName == nullptr) {
    g_config.appName = "Aurora";
  } else {
    g_config.appName = strdup(g_config.appName);
  }
  if (g_config.userPath == nullptr) {
    g_config.userPath = SDL_GetPrefPath(nullptr, g_config.appName);
  } else {
    g_config.userPath = strdup(g_config.userPath);
  }
  if (g_config.cachePath == nullptr) {
    g_config.cachePath = SDL_GetPrefPath(nullptr, g_config.appName);
  } else {
    g_config.cachePath = strdup(g_config.cachePath);
  }
  if (g_config.resourcesPath == nullptr) {
    g_config.resourcesPath = SDL_GetBasePath();
  } else {
    g_config.resourcesPath = strdup(g_config.resourcesPath);
  }
  if (g_config.msaa == 0) {
    g_config.msaa = 1;
  }
  if (g_config.maxTextureAnisotropy == 0) {
    g_config.maxTextureAnisotropy = 16;
  }
  ASSERT(window::initialize(), "Error initializing window");

  g_sdlCustomEventsStart = SDL_RegisterEvents(2);
  ASSERT(g_sdlCustomEventsStart, "Failed to allocate user events: {}", SDL_GetError());
  ASSERT(window::initialize_event_watch(), "Error initializing SDL event watch");

#ifdef AURORA_ENABLE_GX
  /* Attempt to create a window using the calling application's desired backend */
  AuroraBackend selectedBackend = config.desiredBackend;
  bool windowCreated = false;
#if !defined(_WIN32) && defined(DAWN_ENABLE_BACKEND_DESKTOP_GL)
  // Test: SH_GL_DESKTOP=1 tries Dawn's desktop OpenGL backend first.
  if (std::getenv("SH_GL_DESKTOP") != nullptr && window::create_window(BACKEND_OPENGL)) {
    if (webgpu::initialize(BACKEND_OPENGL, config.allowCpuAdapter)) {
      windowCreated = true;
      selectedBackend = BACKEND_OPENGL;
    } else {
      window::destroy_window();
    }
  }
  if (!windowCreated)
#endif
  if (selectedBackend != BACKEND_AUTO && window::create_window(selectedBackend)) {
    if (webgpu::initialize(selectedBackend, config.allowCpuAdapter)) {
      windowCreated = true;
    } else {
      window::destroy_window();
    }
  }

  if (!windowCreated) {
    for (const auto backendType : PreferredBackendOrder) {
      selectedBackend = backendType;
      if (!window::create_window(selectedBackend)) {
        continue;
      }
      if (webgpu::initialize(selectedBackend, config.allowCpuAdapter)) {
        windowCreated = true;
        break;
      } else {
        window::destroy_window();
      }
    }
  }

  ASSERT(windowCreated, "Error creating window: {}", SDL_GetError());

  // Initialize SDL_Renderer for ImGui when we can't use a Dawn backend
  if (webgpu::g_backendType == wgpu::BackendType::Null) {
    ASSERT(window::create_renderer(), "Failed to initialize SDL renderer: {}", SDL_GetError());
  }
#else
  AuroraBackend selectedBackend = BACKEND_NULL;
  ASSERT(window::create_window(BACKEND_NULL), "Error creating window: {}", SDL_GetError());
  ASSERT(window::create_renderer(), "Failed to initialize SDL renderer: {}", SDL_GetError());
#endif

  window::show_window();

#ifdef AURORA_ENABLE_GX
  gfx::initialize();

  imgui::create_context();
#endif
  const auto size = window::get_window_size();
  Log.info("Using framebuffer size {}x{} scale {}", size.fb_width, size.fb_height, size.scale);
#ifdef AURORA_ENABLE_GX
  if (g_config.imGuiInitCallback != nullptr) {
    g_config.imGuiInitCallback(&size);
  }
  imgui::initialize();
#endif

#ifdef AURORA_ENABLE_RMLUI
  rmlui::initialize(size);
#endif

  g_initialFrame = true;
  g_config.desiredBackend = selectedBackend;
  return {
      .backend = selectedBackend,
      .userPath = g_config.userPath,
      .cachePath = g_config.cachePath,
      .window = window::get_sdl_window(),
      .windowSize = size,
  };
}

void shutdown() noexcept {
#ifdef AURORA_ENABLE_GX
  gfx::render_worker::synchronize();
#ifdef AURORA_ENABLE_RMLUI
  rmlui::shutdown();
#endif
  imgui::shutdown();
  gfx::shutdown();
  webgpu::shutdown();
#endif
  input::shutdown();
  window::shutdown();
}

const AuroraEvent* update() noexcept {
  ZoneScoped;
  if (g_initialFrame) {
    g_initialFrame = false;
    input::initialize();
  }
  if (const int req = g_fullscreenReq.exchange(-1); req >= 0 && window::get_fullscreen() != (req != 0))
    window::set_fullscreen(req != 0);
  return window::poll_events();
}

bool begin_frame() noexcept {
  ZoneScoped;
#ifdef AURORA_ENABLE_GX
  {
    if (!window::is_presentable()) {
      webgpu::release_surface();
      return false;
    }
    if (window::is_paused()) {
      return false;
    }
    if (!g_surface) {
      webgpu::refresh_surface(true);
      if (!g_surface) {
        return false;
      }
    }
  }

  static const bool s_imguiEvery = std::getenv("SH_IMGUI_EVERY") != nullptr;
  g_imguiSkipped = g_lightPresent && !s_imguiEvery && g_imguiLastVerts == 0 && g_sideBars <= 0.f && !g_fpsOverlay;
  if (!g_imguiSkipped) {
  imgui::new_frame(window::get_window_size());
  if (g_sideBars > 0.f) {
    // Side bars of a 4:3 video in a wider window (the EFB clear there is not black).
    const ImVec2 ds = ImGui::GetIO().DisplaySize;
    const float bw = std::ceil(ds.x * g_sideBars);
    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    bg->AddRectFilled(ImVec2(0.f, 0.f), ImVec2(bw, ds.y), IM_COL32(0, 0, 0, 255));
    bg->AddRectFilled(ImVec2(ds.x - bw, 0.f), ImVec2(ds.x, ds.y), IM_COL32(0, 0, 0, 255));
  }
  if (g_fpsOverlay) {
    // FPS counter, top-left corner.
    char text[32];
    std::snprintf(text, sizeof text, "%.0f FPS", aurora::gfx::calculate_fps());
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float size = 22.f * window::get_window_size().scale;
    const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.f, text);
    dl->AddRectFilled(ImVec2(6.f, 6.f), ImVec2(14.f + ts.x, 10.f + ts.y), IM_COL32(0, 0, 0, 150), 4.f);
    dl->AddText(ImGui::GetFont(), size, ImVec2(10.f, 8.f), IM_COL32(255, 255, 80, 255), text);
  }
  if (g_recompMenu != nullptr) {
    // F11 or Alt+Enter: toggle fullscreen.
    if (ImGui::IsKeyPressed(ImGuiKey_F11, false) ||
        (ImGui::GetIO().KeyAlt && ImGui::IsKeyPressed(ImGuiKey_Enter, false))) {
      *g_recompMenu->fullscreen = !*g_recompMenu->fullscreen;
      if (g_recompMenu->apply != nullptr)
        g_recompMenu->apply();
    }
    // (No startup hint: the user asked for the corner text about options / F11 to go.)
    pcmenu::draw(g_recompMenu);
  }
  }
  if (!gfx::begin_frame()) {
    return false;
  }
#endif
  return true;
}

void end_frame() noexcept {
  ZoneScoped;
#ifdef AURORA_ENABLE_GX
  gx::fifo::drain();
  gfx::finish();
  if (g_logoCounter != nullptr && !g_imguiSkipped) {
    static std::uint32_t s_logoSeen = 0;
    static int s_logoHold = 0;  // frames the bars stay after the last logo draw
    static const int s_logoHoldMax = [] {
      const char* e = std::getenv("SH_LOGO_HOLD");
      return e != nullptr ? std::atoi(e) : 0;
    }();
    const std::uint32_t logos = *g_logoCounter;
    if (logos != s_logoSeen)
      s_logoSeen = logos, s_logoHold = s_logoHoldMax + 1;
    if (s_logoHold > 0) {
      --s_logoHold;
      const ImVec2 ds = ImGui::GetIO().DisplaySize;
      if (g_sideBars <= 0.f && ds.y > 0.f && ds.x * 3.f > ds.y * 4.f) {
        const float bw = std::ceil(0.5f * (ds.x - ds.y * 4.f / 3.f));
        ImDrawList* bg = ImGui::GetBackgroundDrawList();
        bg->AddRectFilled(ImVec2(0.f, 0.f), ImVec2(bw, ds.y), IM_COL32(0, 0, 0, 255));
        bg->AddRectFilled(ImVec2(ds.x - bw, 0.f), ImVec2(ds.x, ds.y), IM_COL32(0, 0, 0, 255));
      }
    }
  }
  imgui::DrawData imguiDrawData;
  if (!g_imguiSkipped) {
    imguiDrawData = imgui::freeze();
    g_imguiLastVerts = ImGui::GetDrawData() != nullptr ? ImGui::GetDrawData()->TotalVtxCount : -1;
  }

  const auto& presentSource = webgpu::present_source();
  const auto viewport = webgpu::calculate_present_viewport(webgpu::g_graphicsConfig.surfaceConfiguration.width,
                                                           webgpu::g_graphicsConfig.surfaceConfiguration.height,
                                                           presentSource.size.width, presentSource.size.height);

  wgpu::BindGroup rmlBindGroup;
  bool rmlOverlay = false;
#if AURORA_ENABLE_RMLUI
  if (rmlui::is_initialized()) {
    auto rmlFrame = rmlui::record_frame(viewport);
    rmlBindGroup = std::move(rmlFrame.bindGroup);
    rmlOverlay = rmlFrame.overlay;
  }
#endif

  gfx::end_frame([rmlBindGroup = std::move(rmlBindGroup), rmlOverlay, viewport,
                  imguiDrawData = std::move(imguiDrawData)](wgpu::CommandEncoder& encoder) {
    // Draws were skipped this frame because their pipelines are still compiling (first run, or
    // the first after an update): keep the last image on screen instead of a frame with holes
    // (team select flashing white, characters drawn in pieces). At most ~2 s.
    static int s_heldFrames = 0;
    const bool hold = gfx::take_skipped_draws() != 0 && s_heldFrames < 120;
    s_heldFrames = hold ? s_heldFrames + 1 : 0;
    // SH_SUBMIT_THREAD: el Submit y el Present van al hilo de envío y el worker sigue con los passes
    // del siguiente present. Antes de pedir la textura del swapchain, el present anterior tiene que
    // estar enviado y presentado; así además los WriteBuffer de aquí abajo (resample, ImGui) quedan
    // detrás de su Submit, como antes.
    const bool async = gfx::submit_async();
    const uint64_t ptId = gfx::render_worker::g_curFrameId;
    gfx::ptrace_mark(ptId, 2);
    gfx::render_worker::drain_submit();
    gfx::ptrace_mark(ptId, 3);
    wgpu::Texture currentTexture;
    wgpu::TextureView currentView;
    auto surfaceStatus = wgpu::SurfaceGetCurrentTextureStatus::Error;
    {
      window::SurfaceLock surfaceLock;
      if (!hold && window::is_presentable() && g_surface) {
        ZoneScopedN("Acquire texture");
        wgpu::SurfaceTexture surfaceTexture;
        g_surface.GetCurrentTexture(&surfaceTexture);
        surfaceStatus = surfaceTexture.status;
        gfx::ptrace_mark(ptId, 4);
        if (surfaceStatus == wgpu::SurfaceGetCurrentTextureStatus::SuccessOptimal) {
          currentTexture = std::move(surfaceTexture.texture);
          currentView = currentTexture.CreateView();
        }
      }
    }

    const bool canPresent = currentTexture && currentView;
    if (canPresent) {
      wgpu::BindGroup presentBindGroup;
      if (rmlBindGroup && !rmlOverlay) {
        presentBindGroup = rmlBindGroup;
      } else {
        const auto& resampledSource = webgpu::resample_present_source(encoder, viewport);
        burst::maybe_copy(encoder, resampledSource);
        // Same source as the last present (the frame buffer, or the resample target): same bind
        // group, not a new one per present (interpolation presents several per game frame).
        // (Never freed: no wgpu release in static destructors at exit.)
        struct CopyCache {
          wgpu::TextureView view;
          wgpu::Sampler sampler;
          wgpu::BindGroup bindGroup;
        };
        static CopyCache* s_copy = new CopyCache();
        if (!s_copy->bindGroup || s_copy->view.Get() != resampledSource.view.Get() ||
            s_copy->sampler.Get() != resampledSource.sampler.Get()) {
          s_copy->bindGroup = webgpu::create_copy_bind_group(resampledSource);
          s_copy->view = resampledSource.view;
          s_copy->sampler = resampledSource.sampler;
        }
        presentBindGroup = s_copy->bindGroup;
      }
      {
        const std::array attachments{
            wgpu::RenderPassColorAttachment{
                .view = currentView,
                .loadOp = wgpu::LoadOp::Clear,
                .storeOp = wgpu::StoreOp::Store,
            },
        };
        const wgpu::RenderPassDescriptor renderPassDescriptor{
            .label = "EFB copy render pass",
            .colorAttachmentCount = attachments.size(),
            .colorAttachments = attachments.data(),
            .timestampWrites = webgpu::gpu_prof::pass_writes("Present blit"),
        };
        const auto pass = encoder.BeginRenderPass(&renderPassDescriptor);
        // Copy EFB -> XFB (swapchain)
        pass.SetPipeline(webgpu::g_CopyPipeline);
        pass.SetBindGroup(0, presentBindGroup, 0, nullptr);
        set_present_viewport(pass, viewport, webgpu::g_graphicsConfig.surfaceConfiguration.width,
                             webgpu::g_graphicsConfig.surfaceConfiguration.height);

        pass.Draw(3);
        if (rmlBindGroup && rmlOverlay) {
          pass.SetPipeline(webgpu::g_CopyPremultipliedAlphaPipeline);
          pass.SetBindGroup(0, rmlBindGroup, 0, nullptr);
          pass.Draw(3);
        }
        pass.End();
      }
      {
        const std::array attachments{
            wgpu::RenderPassColorAttachment{
                .view = currentView,
                .loadOp = wgpu::LoadOp::Load,
                .storeOp = wgpu::StoreOp::Store,
            },
        };
        const wgpu::RenderPassDescriptor renderPassDescriptor{
            .label = "ImGui render pass",
            .colorAttachmentCount = attachments.size(),
            .colorAttachments = attachments.data(),
            .timestampWrites = webgpu::gpu_prof::pass_writes("ImGui"),
        };
        const auto pass = encoder.BeginRenderPass(&renderPassDescriptor);
        pass.SetViewport(0.f, 0.f, static_cast<float>(webgpu::g_graphicsConfig.surfaceConfiguration.width),
                         static_cast<float>(webgpu::g_graphicsConfig.surfaceConfiguration.height), 0.f, 1.f);
        imgui::render(pass, imguiDrawData);
        pass.End();
      }
      if (burst::ui_mode())
        burst::maybe_copy_tex(encoder, currentTexture, currentTexture.GetWidth(), currentTexture.GetHeight(),
                              currentTexture.GetFormat(), true, false);
    } else if (!hold) {
      Log.info("Skipping present; window not presentable");
    }
    webgpu::gpu_prof::frame_end(encoder);
    const int gpuTimeSlot = gfx::gpu_time_end(encoder);
    const wgpu::CommandBufferDescriptor cmdBufDescriptor{.label = "Redraw command buffer"};
    const auto buffer = encoder.Finish(&cmdBufDescriptor);
    gfx::ptrace_mark(ptId, 5);
    gfx::render_worker::post_submit(
        gfx::render_worker::g_curFrameId,
        [buffer, canPresent, hold, surfaceStatus, gpuTimeSlot, ptId] {
          gfx::ptrace_mark(ptId, 6);
          const auto pf0 = std::chrono::steady_clock::now();
          {
            ZoneScopedN("Queue Submit");
            g_queue.Submit(1, &buffer);
#ifndef _WIN32
            // Debug: SH_GPU_SYNC=1 waits for the GPU after every frame (hazard isolation).
            static const bool gpuSync = std::getenv("SH_GPU_SYNC") != nullptr;
            if (gpuSync) {
              bool done = false;
              auto fut = g_queue.OnSubmittedWorkDone(wgpu::CallbackMode::WaitAnyOnly,
                                                     [&done](wgpu::QueueWorkDoneStatus, wgpu::StringView) { done = true; });
              webgpu::g_instance.WaitAny(fut, UINT64_MAX);
            }
#endif
          }
          const auto pf1 = std::chrono::steady_clock::now();
          gfx::ptrace_mark(ptId, 7);
          webgpu::gpu_prof::after_submit();
          gfx::gpu_time_after_submit(gpuTimeSlot);
          burst::after_submit();
          if (canPresent && g_surface) {
            ZoneScopedN("Present");
            wgpu::ConvertibleStatus status = wgpu::Status::Error;
            {
              window::SurfaceLock surfaceLock;
              if (window::is_presentable()) {
                status = g_surface.Present();
              }
            }
            if (status) {
              gfx::ptrace_mark(ptId, 8);
              gfx::after_present();
              if (aurora_present_perf_hook != nullptr)
                aurora_present_perf_hook(
                    std::chrono::duration<double, std::milli>(pf1 - pf0).count(),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pf1).count(),
                    gfx::gpu_time_last_ms());
            } else {
              Log.warn("Surface present failed");
              webgpu::release_surface();
            }
          } else if (g_surface && !hold) {
            switch (surfaceStatus) {
            case wgpu::SurfaceGetCurrentTextureStatus::Timeout:
              Log.warn("Surface texture acquisition timed out");
              break;
            case wgpu::SurfaceGetCurrentTextureStatus::SuccessSuboptimal:
            case wgpu::SurfaceGetCurrentTextureStatus::Outdated:
              Log.info("Surface texture is {}, reconfiguring swapchain", magic_enum::enum_name(surfaceStatus));
              window::push_custom_event(window::CustomEvent::RefreshSurface);
              break;
            case wgpu::SurfaceGetCurrentTextureStatus::Lost:
              Log.warn("Surface texture is {}, releasing surface", magic_enum::enum_name(surfaceStatus));
              webgpu::release_surface();
              break;
            case wgpu::SurfaceGetCurrentTextureStatus::Error:
              Log.warn("Surface texture is {}, dropping surface", magic_enum::enum_name(surfaceStatus));
              g_surface = {};
              break;
            default:
              if (!window::is_presentable()) {
                webgpu::release_surface();
              } else {
                Log.error("Failed to get surface texture: {}", magic_enum::enum_name(surfaceStatus));
              }
              break;
            }
          }
          gfx::after_submit();
        },
        async);

    TracyPlotConfig("aurora: lastVertSize", tracy::PlotFormatType::Memory, false, true, 0);
    TracyPlotConfig("aurora: lastUniformSize", tracy::PlotFormatType::Memory, false, true, 0);
    TracyPlotConfig("aurora: lastIndexSize", tracy::PlotFormatType::Memory, false, true, 0);
    TracyPlotConfig("aurora: lastStorageSize", tracy::PlotFormatType::Memory, false, true, 0);
    TracyPlotConfig("aurora: lastTextureUploadSize", tracy::PlotFormatType::Memory, false, true, 0);

    TracyPlot("aurora: queuedPipelines", static_cast<int64_t>(gfx::g_stats.queuedPipelines));
    TracyPlot("aurora: createdPipelines", static_cast<int64_t>(gfx::g_stats.createdPipelines));
    TracyPlot("aurora: drawCallCount", static_cast<int64_t>(gfx::g_stats.drawCallCount));
    TracyPlot("aurora: mergedDrawCallCount", static_cast<int64_t>(gfx::g_stats.mergedDrawCallCount));
    TracyPlot("aurora: lastVertSize", static_cast<int64_t>(gfx::g_stats.lastVertSize));
    TracyPlot("aurora: lastUniformSize", static_cast<int64_t>(gfx::g_stats.lastUniformSize));
    TracyPlot("aurora: lastIndexSize", static_cast<int64_t>(gfx::g_stats.lastIndexSize));
    TracyPlot("aurora: lastStorageSize", static_cast<int64_t>(gfx::g_stats.lastStorageSize));
    TracyPlot("aurora: lastTextureUploadSize", static_cast<int64_t>(gfx::g_stats.lastTextureUploadSize));
  });

#endif
}
} // namespace
} // namespace aurora

// C API bindings
AuroraInfo aurora_initialize(int argc, char* argv[], const AuroraConfig* config) {
  return aurora::initialize(argc, argv, *config);
}
void aurora_shutdown() { aurora::shutdown(); }
const AuroraEvent* aurora_update() { return aurora::update(); }
bool aurora_begin_frame() { return aurora::begin_frame(); }
void aurora_light_present(bool on) { aurora::g_lightPresent = on; }
void aurora_end_frame() { aurora::end_frame(); }
AuroraBackend aurora_get_backend() { return aurora::g_config.desiredBackend; }
const char* aurora_get_gpu_info() {
  static std::string info;
  const auto str = [](wgpu::StringView v) {
    if (v.data == nullptr)
      return std::string("?");
    return v.length == WGPU_STRLEN ? std::string(v.data) : std::string(v.data, v.length);
  };
  const auto& a = aurora::webgpu::g_adapterInfo;
  info = str(a.device) + " (" + std::string(magic_enum::enum_name(a.adapterType)) + ", vendor " +
         std::to_string(a.vendorID) + ") | " + str(a.description) + " | " +
         std::string(magic_enum::enum_name(aurora::webgpu::g_graphicsConfig.surfaceConfiguration.format)) +
         " | BC " + (aurora::webgpu::g_bcTexturesSupported ? "si" : "no") + ", swizzle " +
         (aurora::webgpu::g_textureComponentSwizzleSupported ? "si" : "no");
  return info.c_str();
}
const AuroraBackend* aurora_get_available_backends(size_t* count) {
  if (count != nullptr) {
    *count = aurora::PreferredBackendOrder.size();
  }
  return aurora::PreferredBackendOrder.data();
}
void aurora_set_log_level(AuroraLogLevel level) { aurora::g_config.logLevel = level; }
void aurora_set_pause_on_focus_lost(bool value) { aurora::g_config.pauseOnFocusLost = value; }
bool aurora_window_focused() { return aurora::window::is_focused(); }
void aurora_set_background_input(bool value) {
  aurora::g_config.allowJoystickBackgroundEvents = value;
  aurora::window::set_background_input(value);
}
void aurora_set_resampler(AuroraSampler sampler) {
#ifdef AURORA_ENABLE_GX
  aurora::webgpu::set_resampler(sampler);
#else
  (void)sampler;
#endif
}

extern "C" void aurora_set_fps_overlay(bool enabled) { aurora::g_fpsOverlay = enabled; }
extern "C" void aurora_set_side_bars(float fraction) { aurora::g_sideBars = fraction; }
extern "C" void aurora_set_logo_counter(const volatile std::uint32_t* counter) { aurora::g_logoCounter = counter; }
extern "C" void aurora_set_fullscreen(bool enabled) {
  if (aurora::g_windowThread != std::thread::id{} && std::this_thread::get_id() != aurora::g_windowThread) {
    aurora::g_fullscreenReq.store(enabled ? 1 : 0);
    return;
  }
  if (aurora::window::get_fullscreen() != enabled)
    aurora::window::set_fullscreen(enabled);
}
