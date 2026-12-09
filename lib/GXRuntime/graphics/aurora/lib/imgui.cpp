#include "imgui.hpp"
#include "pc_menu.hpp"

#include <cstddef>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <webgpu/webgpu_cpp.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_render.h>

#include "internal.hpp"
#include "gfx/render_worker.hpp"
#include "webgpu/gpu.hpp"
#include "window.hpp"

#define IMGUI_IMPL_WEBGPU_BACKEND_DAWN
#include "backends/imgui_impl_sdl3.h"
#include "backends/imgui_impl_sdlrenderer3.h"
#include "backends/imgui_impl_wgpu.h"
#include "tracy/Tracy.hpp"

namespace aurora::imgui {
ImFont* g_menuFont = nullptr;
ImFont* g_hudFont = nullptr;
static float g_scale;
static std::string g_imguiSettings{};
static std::string g_imguiLog{};
static bool g_useSdlRenderer = false;
static std::mutex g_fontMutex;
static std::vector<std::uint8_t> g_pendingFont;
static bool g_fontPending = false;
static constexpr ImWchar kFontRanges[] = {0x0020, 0x00FF, 0x2018, 0x2026, 0x2190, 0x2193, 0x25A0, 0x25CF, 0};

static void load_default_fonts(ImGuiIO& io) {
  io.Fonts->AddFontDefault();
  for (const char* path : {"C:/Windows/Fonts/segoeuib.ttf", "C:/Windows/Fonts/arialbd.ttf"}) {
    if (FILE* f = std::fopen(path, "rb")) {
      std::fclose(f);
      ImFontConfig cfg;
      cfg.OversampleH = 2;
      cfg.OversampleV = 2;
      g_menuFont = io.Fonts->AddFontFromFileTTF(path, 44.f, &cfg, kFontRanges);
      g_hudFont = io.Fonts->AddFontFromFileTTF(path, 48.f, &cfg, kFontRanges);
      if (g_menuFont != nullptr)
        break;
    }
  }
}

static void apply_pending_font() {
  std::vector<std::uint8_t> bytes;
  {
    std::lock_guard lk{g_fontMutex};
    if (!g_fontPending)
      return;
    g_fontPending = false;
    bytes.swap(g_pendingFont);
  }
  ImGuiIO& io = ImGui::GetIO();
  io.Fonts->Clear();
  g_menuFont = nullptr;
  g_hudFont = nullptr;
  if (bytes.empty()) {
    load_default_fonts(io);
    return;
  }
  io.Fonts->AddFontDefault();
  auto add_from_bytes = [&](float sz) -> ImFont* {
    void* buf = IM_ALLOC(bytes.size());
    std::memcpy(buf, bytes.data(), bytes.size());
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.OversampleV = 2;
    cfg.FontDataOwnedByAtlas = true;
    return io.Fonts->AddFontFromMemoryTTF(buf, static_cast<int>(bytes.size()), sz, &cfg, kFontRanges);
  };
  g_menuFont = add_from_bytes(44.f);
  g_hudFont = add_from_bytes(48.f);
  if (g_menuFont == nullptr || g_hudFont == nullptr) {
    io.Fonts->Clear();
    g_menuFont = nullptr;
    g_hudFont = nullptr;
    load_default_fonts(io);
  }
}

static std::vector<SDL_Texture*> g_sdlTextures;
static std::vector<wgpu::Texture> g_wgpuTextures;
static std::unordered_map<ImTextureID, wgpu::Texture> g_wgpuTextureById;  // update_texture

struct DrawData::Impl {
  ImDrawData drawData;
  std::vector<std::unique_ptr<ImDrawList>> drawLists;
};

void create_context() noexcept {
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  g_imguiSettings = std::string{g_config.userPath} + "/imgui.ini";
  g_imguiLog = std::string{g_config.cachePath} + "/imgui.log";
  io.IniFilename = g_imguiSettings.c_str();
  io.LogFilename = g_imguiLog.c_str();
  // Gamepad keys (ImGuiKey_Gamepad*) are only fed by the SDL3 backend with this flag; the PC options
  // menu reads them directly (its windows are not ImGui-navigable).
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
  // Default font stays first (FPS overlay etc.); a large system UI font for the options menu.
  load_default_fonts(io);
}

void initialize() noexcept {
  ZoneScoped;
  SDL_Renderer* renderer = window::get_sdl_renderer();
  ImGui_ImplSDL3_InitForSDLRenderer(window::get_sdl_window(), renderer);
  // All pads drive the menus, not only the first one (player 2 opens the PC menu from their pause).
  ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
  g_useSdlRenderer = renderer != nullptr;
  if (g_useSdlRenderer) {
    ImGui_ImplSDLRenderer3_Init(renderer);
  } else {
    ImGui_ImplWGPU_InitInfo info;
    info.Device = webgpu::g_device.Get();
    info.RenderTargetFormat = static_cast<WGPUTextureFormat>(webgpu::g_graphicsConfig.surfaceConfiguration.format);
    ImGui_ImplWGPU_Init(&info);
  }
}

void shutdown() noexcept {
  ZoneScoped;
  if (g_useSdlRenderer) {
    ImGui_ImplSDLRenderer3_Shutdown();
  } else {
    ImGui_ImplWGPU_Shutdown();
  }
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  for (const auto& texture : g_sdlTextures) {
    SDL_DestroyTexture(texture);
  }
  g_sdlTextures.clear();
  g_wgpuTextures.clear();
  g_wgpuTextureById.clear();
}

void process_event(const SDL_Event& event) noexcept {
  auto renderEvent = event;
  if (g_useSdlRenderer) {
    if (SDL_Renderer* renderer = window::get_sdl_renderer()) {
      SDL_ConvertEventToRenderCoordinates(renderer, &renderEvent);
    }
  }
  ImGui_ImplSDL3_ProcessEvent(&renderEvent);
}

bool wants_capture_event(const SDL_Event& event) noexcept {
  if (ImGui::GetCurrentContext() == nullptr) {
    return false;
  }

  const ImGuiIO& io = ImGui::GetIO();
  switch (event.type) {
  case SDL_EVENT_MOUSE_MOTION:
  case SDL_EVENT_MOUSE_BUTTON_DOWN:
  case SDL_EVENT_MOUSE_BUTTON_UP:
  case SDL_EVENT_MOUSE_WHEEL:
  case SDL_EVENT_FINGER_DOWN:
  case SDL_EVENT_FINGER_MOTION:
  case SDL_EVENT_FINGER_UP:
  case SDL_EVENT_FINGER_CANCELED:
    return io.WantCaptureMouse;
  case SDL_EVENT_KEY_DOWN:
  case SDL_EVENT_KEY_UP:
  case SDL_EVENT_TEXT_INPUT:
    return io.WantCaptureKeyboard || io.WantTextInput;
  default:
    return false;
  }
}

void new_frame(const AuroraWindowSize& size) noexcept {
  ZoneScoped;
  apply_pending_font();
  ImVec2 framebufferScale{
      size.width > 0 ? static_cast<float>(size.native_fb_width) / static_cast<float>(size.width) : 1.0f,
      size.height > 0 ? static_cast<float>(size.native_fb_height) / static_cast<float>(size.height) : 1.0f,
  };
  ImVec2 displaySize{static_cast<float>(size.width), static_cast<float>(size.height)};

  if (g_useSdlRenderer) {
    if (SDL_Renderer* renderer = window::get_sdl_renderer()) {
      float renderScaleX = 1.0f;
      float renderScaleY = 1.0f;
      SDL_GetRenderScale(renderer, &renderScaleX, &renderScaleY);
      if (renderScaleX > 0.0f && renderScaleY > 0.0f &&
          (std::fabs(renderScaleX - 1.0f) > 0.0001f || std::fabs(renderScaleY - 1.0f) > 0.0001f)) {
        int outputWidth = static_cast<int>(size.native_fb_width);
        int outputHeight = static_cast<int>(size.native_fb_height);
        SDL_GetRenderOutputSize(renderer, &outputWidth, &outputHeight);
        displaySize = {
            static_cast<float>(outputWidth) / renderScaleX,
            static_cast<float>(outputHeight) / renderScaleY,
        };
        framebufferScale = {renderScaleX, renderScaleY};
      }
    }
    if (!ImGui::GetIO().Fonts->IsBuilt()) {
      ImGui_ImplSDLRenderer3_DestroyFontsTexture();
      ImGui_ImplSDLRenderer3_CreateFontsTexture();
    }
    ImGui_ImplSDLRenderer3_NewFrame();
    g_scale = size.scale;
  } else {
    // The render worker may still be drawing the previous frame's ImGui data with the backend's
    // pipeline, bind group and buffers (end_frame callback). Recreating the device objects frees
    // them: wait for the worker first. Moving the window to a screen with another scale (or
    // off-screen) did this mid-render: Dawn crashed on a null bind group (#86).
    const auto recreate = [] {
      gfx::render_worker::synchronize();
      ImGui_ImplWGPU_CreateDeviceObjects();
    };
    if (g_scale != size.scale) {
      if (g_scale > 0.f) {
        recreate();
      }
      g_scale = size.scale;
    }
    if (!ImGui::GetIO().Fonts->IsBuilt()) {
      recreate();
    }
    ImGui_ImplWGPU_NewFrame();
  }
  ImGui_ImplSDL3_NewFrame();

  ImGuiIO& io = ImGui::GetIO();
  io.DisplayFramebufferScale = framebufferScale;
  ImGui::GetIO().DisplaySize = displaySize;
  ImGui::NewFrame();
}

extern "C" void aurora_set_shared_font(const uint8_t* ttf_bytes, uint32_t size) {
  std::lock_guard lk{aurora::imgui::g_fontMutex};
  if (ttf_bytes != nullptr && size > 0)
    aurora::imgui::g_pendingFont.assign(ttf_bytes, ttf_bytes + size);
  else
    aurora::imgui::g_pendingFont.clear();
  aurora::imgui::g_fontPending = true;
}

DrawData freeze() noexcept {
  ZoneScoped;
  ImGui::Render();

  auto* data = ImGui::GetDrawData();
  data->FramebufferScale = ImGui::GetIO().DisplayFramebufferScale;
  auto frozen = std::make_shared<DrawData::Impl>();
  frozen->drawData = *data;
  frozen->drawLists.reserve(data->CmdListsCount);
  frozen->drawData.CmdLists.resize(data->CmdListsCount);
  for (int i = 0; i < data->CmdListsCount; ++i) {
    frozen->drawLists.emplace_back(data->CmdLists[i]->CloneOutput());
    frozen->drawData.CmdLists[i] = frozen->drawLists.back().get();
  }
  return DrawData{std::move(frozen)};
}

void render(const wgpu::RenderPassEncoder& pass, const DrawData& drawData) noexcept {
  ZoneScoped;

  if (!drawData.m_impl) {
    return;
  }
  auto* data = &drawData.m_impl->drawData;
  if (data->CmdListsCount == 0) {
    return;
  }
  if (g_useSdlRenderer) {
    SDL_Renderer* renderer = window::get_sdl_renderer();
    SDL_RenderClear(renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(data, renderer);
    SDL_RenderPresent(renderer);
  } else {
    pass.PushDebugGroup("Aurora: Dear Imgui");
    ImGui_ImplWGPU_RenderDrawData(data, pass.Get());
    pass.PopDebugGroup();
  }
}

ImTextureID add_texture(uint32_t width, uint32_t height, const uint8_t* data) noexcept {
  if (SDL_Renderer* renderer = window::get_sdl_renderer()) {
    SDL_Texture* texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, width, height);
    SDL_UpdateTexture(texture, nullptr, data, width * 4);
    SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);
    g_sdlTextures.push_back(texture);
    return reinterpret_cast<ImTextureID>(texture);
  }
  const wgpu::Extent3D size{
      .width = width,
      .height = height,
      .depthOrArrayLayers = 1,
  };
  const wgpu::TextureDescriptor textureDescriptor{
      .label = "imgui texture",
      .usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst,
      .dimension = wgpu::TextureDimension::e2D,
      .size = size,
      .format = wgpu::TextureFormat::RGBA8Unorm,
      .mipLevelCount = 1,
      .sampleCount = 1,
  };
  const wgpu::TextureViewDescriptor textureViewDescriptor{
      .label = "imgui texture view",
      .format = wgpu::TextureFormat::RGBA8Unorm,
      .dimension = wgpu::TextureViewDimension::e2D,
      .mipLevelCount = WGPU_MIP_LEVEL_COUNT_UNDEFINED,
      .arrayLayerCount = WGPU_ARRAY_LAYER_COUNT_UNDEFINED,
  };
  auto texture = webgpu::g_device.CreateTexture(&textureDescriptor);
  auto textureView = texture.CreateView(&textureViewDescriptor);
  {
    // The whole upload runs on the render worker: mapping/unmapping a buffer here, on the
    // main thread, raced with the worker's queue work inside Dawn (crash in Buffer::Unmap
    // when the F1 menu uploaded an example photo while the game was rendering).
    std::vector<uint8_t> pixels(data, data + static_cast<size_t>(width) * height * 4u);
    gfx::render_worker::enqueue_work([texture, pixels = std::move(pixels), size] {
      const wgpu::TexelCopyTextureInfo dst{
          .texture = texture,
      };
      const wgpu::TexelCopyBufferLayout layout{
          .bytesPerRow = size.width * 4u,
          .rowsPerImage = size.height,
      };
      webgpu::g_queue.WriteTexture(&dst, pixels.data(), pixels.size(), &layout, &size);
    });
  }
  g_wgpuTextures.push_back(texture);
  const auto id = reinterpret_cast<ImTextureID>(textureView.MoveToCHandle());
  g_wgpuTextureById.emplace(id, texture);
  return id;
}

// New pixels for a texture made by add_texture, same size (the PC menu's backdrop is read back at
// every opening: one texture rewritten instead of a new one each time, which were never freed).
bool update_texture(ImTextureID id, uint32_t width, uint32_t height, const uint8_t* data) noexcept {
  if (SDL_Renderer* renderer = window::get_sdl_renderer()) {
    auto* texture = reinterpret_cast<SDL_Texture*>(id);
    float tw = 0.f, th = 0.f;
    if (texture == nullptr || !SDL_GetTextureSize(texture, &tw, &th) || static_cast<uint32_t>(tw) != width ||
        static_cast<uint32_t>(th) != height)
      return false;
    return SDL_UpdateTexture(texture, nullptr, data, static_cast<int>(width * 4));
  }
  const auto it = g_wgpuTextureById.find(id);
  if (it == g_wgpuTextureById.end() || it->second.GetWidth() != width || it->second.GetHeight() != height)
    return false;
  const wgpu::Extent3D size{
      .width = width,
      .height = height,
      .depthOrArrayLayers = 1,
  };
  std::vector<uint8_t> pixels(data, data + static_cast<size_t>(width) * height * 4u);
  gfx::render_worker::enqueue_work([texture = it->second, pixels = std::move(pixels), size] {
    const wgpu::TexelCopyTextureInfo dst{
        .texture = texture,
    };
    const wgpu::TexelCopyBufferLayout layout{
        .bytesPerRow = size.width * 4u,
        .rowsPerImage = size.height,
    };
    webgpu::g_queue.WriteTexture(&dst, pixels.data(), pixels.size(), &layout, &size);
  });
  return true;
}
} // namespace aurora::imgui

// C bindings
extern "C" {
ImTextureID aurora_imgui_add_texture(uint32_t width, uint32_t height, const void* rgba8) {
  return aurora::imgui::add_texture(width, height, static_cast<const uint8_t*>(rgba8));
}
bool aurora_imgui_update_texture(ImTextureID id, uint32_t width, uint32_t height, const void* rgba8) {
  return aurora::imgui::update_texture(id, width, height, static_cast<const uint8_t*>(rgba8));
}
}
