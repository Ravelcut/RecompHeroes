#include "BackendBinding.hpp"

#include <memory>

#if defined(SDL_PLATFORM_LINUX) || defined(__linux__)
#include <cstdlib>
#include <dlfcn.h>
#endif

#if !defined(SDL_PLATFORM_MACOS) && !defined(SDL_PLATFORM_IOS) && !defined(SDL_PLATFORM_TVOS)
#include <SDL3/SDL_video.h>
#endif

namespace aurora::webgpu::utils {
std::shared_ptr<wgpu::ChainedStruct> SetupWindowAndGetSurfaceDescriptorCocoa(SDL_Window* window);

#if defined(SDL_PLATFORM_LINUX)
// X11: the surface gets an X connection of its own. On SDL's, the Vulkan swapchain held the
// connection's lock while it presented (present thread) and the window thread's event pump
// (SDL_PollEvent -> XCheckIfEvent) waited for it: about 5 ms of each game frame on the thread the
// game waits on. A window can be drawn to from any connection. libX11 is SDL's (already loaded):
// opened by name, no new link dependency. SH_X11_OWN_DISPLAY=0: SDL's connection, as before.
static void* surface_x11_display(void* sdlDisplay) {
  static void* s_display = [sdlDisplay]() -> void* {
    const char* e = std::getenv("SH_X11_OWN_DISPLAY");
    if (e != nullptr && *e == '0')
      return nullptr;
    void* lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (lib == nullptr)
      return nullptr;
    using OpenFn = void* (*)(const char*);
    using NameFn = char* (*)(void*);
    const auto open = reinterpret_cast<OpenFn>(dlsym(lib, "XOpenDisplay"));
    const auto name = reinterpret_cast<NameFn>(dlsym(lib, "XDisplayString"));
    if (open == nullptr)
      return nullptr;
    return open(name != nullptr && sdlDisplay != nullptr ? name(sdlDisplay) : nullptr);
  }();
  return s_display != nullptr ? s_display : sdlDisplay;
}
#endif

std::shared_ptr<wgpu::ChainedStruct> SetupWindowAndGetSurfaceDescriptor(SDL_Window* window) {
#if defined(SDL_PLATFORM_MACOS) || defined(SDL_PLATFORM_IOS) || defined(SDL_PLATFORM_TVOS)
  return SetupWindowAndGetSurfaceDescriptorCocoa(window);
#else
  const auto props = SDL_GetWindowProperties(window);
#if defined(SDL_PLATFORM_ANDROID)
  std::shared_ptr<wgpu::SurfaceSourceAndroidNativeWindow> desc =
      std::make_shared<wgpu::SurfaceSourceAndroidNativeWindow>();
  desc->window = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr);
  return std::move(desc);
#elif defined(SDL_PLATFORM_WIN32)
  std::shared_ptr<wgpu::SurfaceSourceWindowsHWND> desc = std::make_shared<wgpu::SurfaceSourceWindowsHWND>();
  desc->hwnd = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
  desc->hinstance = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER, nullptr);
  return std::move(desc);
#elif defined(SDL_PLATFORM_LINUX)
  const char* driver = SDL_GetCurrentVideoDriver();
  if (SDL_strcmp(driver, "wayland") == 0) {
    std::shared_ptr<wgpu::SurfaceSourceWaylandSurface> desc = std::make_shared<wgpu::SurfaceSourceWaylandSurface>();
    desc->display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
    desc->surface = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
    return std::move(desc);
  }
  if (SDL_strcmp(driver, "x11") == 0) {
    std::shared_ptr<wgpu::SurfaceSourceXlibWindow> desc = std::make_shared<wgpu::SurfaceSourceXlibWindow>();
    desc->display = surface_x11_display(SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr));
    desc->window = SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    return std::move(desc);
  }
#endif
  return nullptr;
#endif
}

} // namespace aurora::webgpu::utils
