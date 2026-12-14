#include "input.hpp"
#include "device.hpp"
#include "internal.hpp"

#include "magic_enum.hpp"

#include <SDL3/SDL_haptic.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_iostream.h>

#include <absl/container/flat_hash_map.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <string>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <objbase.h>
#include <dinput.h>
#endif

using namespace std::string_view_literals;

namespace aurora::input {
Module Log("aurora::input");
// Controller lines reach the game's log whatever aurora's log level (its default drops info):
// RecompLauncher reports carry only that file (aurora_backend.cpp log_callback forwards this module).
template <typename... T>
void Note(fmt::format_string<T...> fmt, T&&... args) noexcept {
  const std::string m = fmt::format(fmt, std::forward<T>(args)...);
  log_internal(LOG_INFO, "aurora::input", m.c_str(), static_cast<unsigned int>(m.size()));
}
absl::flat_hash_map<Uint32, GameController> g_GameControllers;
std::recursive_mutex g_GameControllersMutex;

namespace {
constexpr uint32_t kPortPreferencesMagic = SBIG('CPRT');
constexpr uint32_t kPortPreferencesVersion = 3;
constexpr uint32_t kMaxPersistedStringLength = 256;
constexpr uint16_t kDefaultDeviceRumbleIntensityLow = 0x8000;
constexpr uint16_t kDefaultDeviceRumbleIntensityHigh = 0x8000;

enum class PortPreferenceState : uint8_t {
  Unset = 0,
  None = 1,
  Controller = 2,
};

struct ControllerIdentity {
  std::string guid;
  std::string serial;
};

struct PortPreference {
  PortPreferenceState state = PortPreferenceState::Unset;
  ControllerIdentity identity;
};

struct DevicePreference {
  uint16_t rumbleIntensityLow = kDefaultDeviceRumbleIntensityLow;
  uint16_t rumbleIntensityHigh = kDefaultDeviceRumbleIntensityHigh;
};

std::array<PortPreference, PAD_MAX_CONTROLLERS> g_portPreferences;
DevicePreference g_devicePreference;
bool g_portPreferencesLoaded = false;

std::string port_preferences_path() {
  if (g_config.userPath == nullptr) {
    return {};
  }

  std::string path{g_config.userPath};
  if (!path.empty() && path.back() != '/' && path.back() != '\\') {
    path += '/';
  }
  path += "controller_ports.dat";
  return path;
}

std::string normalize_serial(const char* serial) {
  std::string normalized;
  if (serial == nullptr) {
    return normalized;
  }

  for (const char* c = serial; *c != '\0'; ++c) {
    if (*c == ':' || *c == '-') {
      continue;
    }
    normalized += *c >= 'A' && *c <= 'Z' ? static_cast<char>(*c - 'A' + 'a') : *c;
  }
  return normalized;
}

bool serial_matches(const std::string& saved, const std::string& current) {
  return !saved.empty() && !current.empty() && normalize_serial(saved.c_str()) == normalize_serial(current.c_str());
}

ControllerIdentity controller_identity(const GameController& controller) {
  ControllerIdentity identity;
  char guid[33] = {};
  SDL_GUIDToString(SDL_GetGamepadGUIDForID(SDL_GetGamepadID(controller.m_controller)), guid, sizeof(guid));
  identity.guid = guid;
  identity.serial = normalize_serial(SDL_GetGamepadSerial(controller.m_controller));
  return identity;
}

bool read_exact(SDL_IOStream* file, void* dst, size_t size) {
  auto* bytes = static_cast<uint8_t*>(dst);
  size_t total = 0;
  while (total < size) {
    const size_t read = SDL_ReadIO(file, bytes + total, size - total);
    if (read == 0) {
      return false;
    }
    total += read;
  }
  return true;
}

bool write_exact(SDL_IOStream* file, const void* src, size_t size) {
  auto* bytes = static_cast<const uint8_t*>(src);
  size_t total = 0;
  while (total < size) {
    const size_t written = SDL_WriteIO(file, bytes + total, size - total);
    if (written == 0) {
      return false;
    }
    total += written;
  }
  return true;
}

template <typename T>
bool read_value(SDL_IOStream* file, T& value) {
  return read_exact(file, &value, sizeof(value));
}

template <typename T>
bool write_value(SDL_IOStream* file, const T& value) {
  return write_exact(file, &value, sizeof(value));
}

bool read_string(SDL_IOStream* file, std::string& value) {
  uint32_t size = 0;
  if (!read_value(file, size) || size > kMaxPersistedStringLength) {
    return false;
  }

  value.resize(size);
  return size == 0 || read_exact(file, value.data(), size);
}

bool write_string(SDL_IOStream* file, const std::string& value) {
  const uint32_t size = static_cast<uint32_t>(std::min<size_t>(value.size(), kMaxPersistedStringLength));
  return write_value(file, size) && (size == 0 || write_exact(file, value.data(), size));
}

bool read_identity(SDL_IOStream* file, ControllerIdentity& identity) {
  return read_string(file, identity.guid) && read_string(file, identity.serial);
}

bool write_identity(SDL_IOStream* file, const ControllerIdentity& identity) {
  return write_string(file, identity.guid) && write_string(file, identity.serial);
}

bool read_port_preferences_file(std::array<PortPreference, PAD_MAX_CONTROLLERS>& preferences) {
  const auto path = port_preferences_path();
  if (path.empty()) {
    return true;
  }

  SDL_IOStream* file = SDL_IOFromFile(path.c_str(), "rb");
  if (file == nullptr) {
    return true;
  }

  uint32_t magic = 0;
  uint32_t version = 0;
  bool ok = read_value(file, magic) && read_value(file, version) && magic == kPortPreferencesMagic &&
            (version == 2 || version == kPortPreferencesVersion);

  for (auto& preference : preferences) {
    uint8_t state = 0;
    ControllerIdentity identity;
    ok = ok && read_value(file, state) && state <= static_cast<uint8_t>(PortPreferenceState::Controller) &&
         read_identity(file, identity);
    if (ok) {
      preference.state = static_cast<PortPreferenceState>(state);
      preference.identity = std::move(identity);
    }
  }
  if (ok && version >= 3) {
    ok = read_value(file, g_devicePreference.rumbleIntensityLow) &&
         read_value(file, g_devicePreference.rumbleIntensityHigh);
  }

  SDL_CloseIO(file);
  if (!ok) {
    Log.warn("Ignoring invalid controller port preference file '{}'", path);
  }
  return ok;
}

void ensure_port_preferences_loaded() {
  if (g_portPreferencesLoaded) {
    return;
  }

  // Sonic Heroes: controller ports only last the session (the 2P Co-op menu moves controllers
  // between players; every run starts with the default order again). The file keeps the rumble
  // intensity; ports saved by older builds are read and ignored.
  std::array<PortPreference, PAD_MAX_CONTROLLERS> preferences;
  read_port_preferences_file(preferences);
  g_portPreferencesLoaded = true;
}

void save_port_preferences() {
  const auto path = port_preferences_path();
  if (path.empty()) {
    return;
  }

  if (!SDL_CreateDirectory(g_config.userPath)) {
    Log.warn("Failed to create controller port preference directory '{}': {}", g_config.userPath, SDL_GetError());
    return;
  }

  SDL_IOStream* file = SDL_IOFromFile(path.c_str(), "wb");
  if (file == nullptr) {
    Log.warn("Failed to open controller port preference file '{}': {}", path, SDL_GetError());
    return;
  }

  bool ok = write_value(file, kPortPreferencesMagic) && write_value(file, kPortPreferencesVersion);
  for (size_t i = 0; i < g_portPreferences.size(); ++i) {
    const PortPreference unset{};  // ports are not saved (ensure_port_preferences_loaded)
    ok = ok && write_value(file, static_cast<uint8_t>(unset.state)) && write_identity(file, unset.identity);
  }
  ok = ok && write_value(file, g_devicePreference.rumbleIntensityLow) &&
       write_value(file, g_devicePreference.rumbleIntensityHigh);

  if (!SDL_FlushIO(file)) {
    ok = false;
  }
  if (!SDL_CloseIO(file)) {
    ok = false;
  }
  if (!ok) {
    Log.warn("Failed to write controller port preference file '{}': {}", path, SDL_GetError());
  }
}

enum class IdentityMatch {
  None,
  Fallback,
  Exact,
};

IdentityMatch identity_match(const ControllerIdentity& saved, const ControllerIdentity& current) {
  if (saved.guid.empty()) {
    return IdentityMatch::None;
  }
  if (saved.guid == current.guid) {
    return saved.serial.empty() || serial_matches(saved.serial, current.serial) ? IdentityMatch::Exact
                                                                                : IdentityMatch::None;
  }
  if (!serial_matches(saved.serial, current.serial)) {
    return IdentityMatch::None;
  }

  // Attempt to match against VID/PID as a fallback if the GUID changes
  uint16_t savedVendor = 0;
  uint16_t savedProduct = 0;
  uint16_t currentVendor = 0;
  uint16_t currentProduct = 0;
  SDL_GetJoystickGUIDInfo(SDL_StringToGUID(saved.guid.c_str()), &savedVendor, &savedProduct, nullptr, nullptr);
  SDL_GetJoystickGUIDInfo(SDL_StringToGUID(current.guid.c_str()), &currentVendor, &currentProduct, nullptr, nullptr);
  return savedVendor != 0 && savedVendor == currentVendor && savedProduct != 0 && savedProduct == currentProduct
             ? IdentityMatch::Fallback
             : IdentityMatch::None;
}

bool is_instance_claimed(const std::array<Uint32, PAD_MAX_CONTROLLERS>& claimedControllers, size_t claimedCount,
                         Uint32 instance) {
  return std::find(claimedControllers.begin(), claimedControllers.begin() + claimedCount, instance) !=
         claimedControllers.begin() + claimedCount;
}

void apply_port_preferences() noexcept {
  ensure_port_preferences_loaded();
  if (!std::any_of(g_portPreferences.begin(), g_portPreferences.end(),
                   [](const auto& preference) { return preference.state != PortPreferenceState::Unset; })) {
    return;
  }

  for (auto& [instance, controller] : g_GameControllers) {
    const int32_t player = SDL_GetGamepadPlayerIndex(controller.m_controller);
    if (player >= 0 && player < PAD_MAX_CONTROLLERS && g_portPreferences[player].state != PortPreferenceState::Unset) {
      // Keep SDL's default player assignment from taking explicitly configured ports
      SDL_SetGamepadPlayerIndex(controller.m_controller, -1);
    }
  }

  std::array<Uint32, PAD_MAX_CONTROLLERS> claimedControllers{};
  size_t claimedCount = 0;
  for (uint32_t port = 0; port < g_portPreferences.size(); ++port) {
    const auto& preference = g_portPreferences[port];
    if (preference.state != PortPreferenceState::Controller) {
      continue;
    }

    Uint32 fallbackInstance = 0;
    GameController* fallbackController = nullptr;
    for (auto& [instance, controller] : g_GameControllers) {
      if (is_instance_claimed(claimedControllers, claimedCount, instance)) {
        continue;
      }

      switch (identity_match(preference.identity, controller_identity(controller))) {
      case IdentityMatch::Exact:
        SDL_SetGamepadPlayerIndex(controller.m_controller, static_cast<int32_t>(port));
        claimedControllers[claimedCount++] = instance;
        fallbackController = nullptr;
        break;
      case IdentityMatch::Fallback:
        // Prefer any later exact match before claiming a fallback candidate
        if (fallbackController == nullptr) {
          fallbackInstance = instance;
          fallbackController = &controller;
        }
        continue;
      case IdentityMatch::None:
        continue;
      }
      break;
    }

    if (fallbackController != nullptr) {
      SDL_SetGamepadPlayerIndex(fallbackController->m_controller, static_cast<int32_t>(port));
      claimedControllers[claimedCount++] = fallbackInstance;
    }
  }
}
} // namespace

GameController* get_controller_for_player(uint32_t player) noexcept {
  for (auto& [which, controller] : g_GameControllers) {
    if (player_index(which) == player) {
      return &controller;
    }
  }

#if 0
  /* If we don't have a controller assigned to this port use the first unassigned controller */
  if (!g_GameControllers.empty()) {
    int32_t availIndex = -1;
    GameController* ct = nullptr;
    for (auto& controller : g_GameControllers) {
      if (player_index(controller.first) == -1) {
        availIndex = controller.first;
        ct = &controller.second;
        break;
      }
    }
    if (availIndex != -1) {
      set_player_index(availIndex, player);
      return ct;
    }
  }
#endif
  return nullptr;
}

Sint32 get_instance_for_player(uint32_t player) noexcept {
  for (const auto& [which, controller] : g_GameControllers) {
    if (player_index(which) == player) {
      return which;
    }
  }

  return {};
}

SDL_JoystickID add_controller(SDL_JoystickID which) noexcept {
  std::lock_guard lock{g_GameControllersMutex};
  auto* ctrl = SDL_OpenGamepad(which);
  if (ctrl != nullptr) {
    GameController controller;
    controller.m_controller = ctrl;
    controller.m_index = which;
    controller.m_vid = SDL_GetGamepadVendor(ctrl);
    controller.m_pid = SDL_GetGamepadProduct(ctrl);
    if (controller.m_vid == 0x05ac /* USB_VENDOR_APPLE */ && controller.m_pid == 3) {
      // Ignore Apple TV remote
      SDL_CloseGamepad(ctrl);
      return -1;
    }
    controller.m_isGameCube = controller.m_vid == 0x057E && controller.m_pid == 0x0337;
    if (controller.m_isGameCube ||
        (SDL_GetGamepadType(ctrl) == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO && controller.m_pid == 0x2073)) {
      controller.m_deadZones.emulateTriggers = false;
    }
    const auto props = SDL_GetGamepadProperties(ctrl);
    controller.m_hasRumble = SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, true);
    controller.m_hasRgbLed = SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, false);
    SDL_JoystickID instance = SDL_GetJoystickID(SDL_GetGamepadJoystick(ctrl));
    Note("Added controller '{}' (instance {}, vid {:04x}, pid {:04x}, type {})",
             SDL_GetGamepadName(ctrl) != nullptr ? SDL_GetGamepadName(ctrl) : "unknown", instance, controller.m_vid,
             controller.m_pid, static_cast<int>(SDL_GetGamepadType(ctrl)));
    g_GameControllers[instance] = controller;
    apply_port_preferences();
    return instance;
  }

  return -1;
}

void remove_controller(Uint32 instance) noexcept {
  std::lock_guard lock{g_GameControllersMutex};
  if (auto it = g_GameControllers.find(instance); it != g_GameControllers.end()) {
    Note("Removed controller '{}' (instance {})",
             SDL_GetGamepadName(it->second.m_controller) != nullptr ? SDL_GetGamepadName(it->second.m_controller)
                                                                    : "unknown",
             instance);
    SDL_CloseGamepad(it->second.m_controller);
    g_GameControllers.erase(it);
    apply_port_preferences();
  }
}

bool is_gamecube(Uint32 instance) noexcept {
  if (auto it = g_GameControllers.find(instance); it != g_GameControllers.end()) {
    return it->second.m_isGameCube;
  }
  return false;
}

int32_t player_index(Uint32 instance) noexcept {
  if (auto it = g_GameControllers.find(instance); it != g_GameControllers.end()) {
    return SDL_GetGamepadPlayerIndex(it->second.m_controller);
  }
  return -1;
}

void set_player_index(Uint32 instance, Sint32 index) noexcept {
  if (auto it = g_GameControllers.find(instance); it != g_GameControllers.end()) {
    SDL_SetGamepadPlayerIndex(it->second.m_controller, index);
  }
}

std::string controller_name(Uint32 instance) noexcept {
  if (auto it = g_GameControllers.find(instance); it != g_GameControllers.end()) {
    const auto* name = SDL_GetGamepadName(it->second.m_controller);
    if (name != nullptr) {
      return {name};
    }
  }
  return {};
}

bool controller_has_rumble(Uint32 instance) noexcept {
  if (auto it = g_GameControllers.find(instance); it != g_GameControllers.end()) {
    return it->second.m_hasRumble;
  }
  return false;
}

void controller_rumble(uint32_t instance, uint16_t low_freq_intensity, uint16_t high_freq_intensity,
                       uint16_t duration_ms) noexcept {
  if (auto it = g_GameControllers.find(instance); it != g_GameControllers.end()) {
    SDL_RumbleGamepad(it->second.m_controller, low_freq_intensity, high_freq_intensity, duration_ms);
  }
}

void get_device_rumble_intensity(uint16_t* low_freq_intensity, uint16_t* high_freq_intensity) noexcept {
  ensure_port_preferences_loaded();
  *low_freq_intensity = g_devicePreference.rumbleIntensityLow;
  *high_freq_intensity = g_devicePreference.rumbleIntensityHigh;
}

void set_device_rumble_intensity(const uint16_t low_freq_intensity, const uint16_t high_freq_intensity) noexcept {
  ensure_port_preferences_loaded();
  g_devicePreference.rumbleIntensityLow = low_freq_intensity;
  g_devicePreference.rumbleIntensityHigh = high_freq_intensity;
  save_port_preferences();
}

uint32_t controller_count() noexcept { return g_GameControllers.size(); }

void persist_controller_for_player(uint32_t player, const GameController* controller) noexcept {
  if (player >= PAD_MAX_CONTROLLERS) {
    return;
  }

  ensure_port_preferences_loaded();
  if (controller != nullptr) {
    g_portPreferences[player].state = PortPreferenceState::Controller;
    g_portPreferences[player].identity = controller_identity(*controller);
  } else {
    g_portPreferences[player].state = PortPreferenceState::None;
    g_portPreferences[player].identity = {};
  }
  save_port_preferences();
}

#ifdef _WIN32
// DirectInput (#85). SDL enumerates DirectInput devices inside SDL_Init and a broken Bluetooth pad
// (a DualSense whose pairing changed under another OS) blocked it ~40 s before the window existed.
// SH_DIRECTINPUT (ini directinput) = auto (default) / on / off. auto: start without DirectInput
// (XInput, HIDAPI and RawInput cover Xbox, PlayStation and Switch pads); a worker thread asks
// DirectInput for game controllers with a time limit; if it answers and sees more of them than SDL
// has, the joystick subsystems restart with DirectInput (old generic pads). If it hangs, it is left
// alone and the game runs without it. SDL_JOYSTICK_DIRECTINPUT in the environment wins over all this.
namespace {
enum class DiProbe : int { None, Running, Found, Done };
std::atomic<int> g_diProbe{static_cast<int>(DiProbe::None)};
std::atomic<int> g_diCount{0};
Uint64 g_diProbeStart = 0;

BOOL CALLBACK di_count_cb(LPCDIDEVICEINSTANCEW, LPVOID ctx) {
  ++*static_cast<int*>(ctx);
  return DIENUM_CONTINUE;
}

void di_probe_thread() {
  int count = -1;
  if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
    if (HMODULE dll = LoadLibraryW(L"dinput8.dll")) {
      using Create = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
      static const GUID kIID_IDirectInput8W = {0xBF798031, 0x483A, 0x4DA2, {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
      if (auto create = reinterpret_cast<Create>(GetProcAddress(dll, "DirectInput8Create"))) {
        IDirectInput8W* di = nullptr;
        if (SUCCEEDED(create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, kIID_IDirectInput8W,
                             reinterpret_cast<void**>(&di), nullptr)) && di != nullptr) {
          int n = 0;
          if (SUCCEEDED(di->EnumDevices(DI8DEVCLASS_GAMECTRL, di_count_cb, &n, DIEDFL_ATTACHEDONLY)))
            count = n;
          di->Release();
        }
      }
    }
    CoUninitialize();
  }
  g_diCount = count;
  // An answer after the 3 s limit is ignored: DirectInput that slow is the broken pad, and restarting
  // the joysticks with it would block the main thread (and the game thread on SDL's joystick lock).
  int running = static_cast<int>(DiProbe::Running);
  g_diProbe.compare_exchange_strong(running, static_cast<int>(DiProbe::Found));
}

const char* di_mode() {
  const char* m = std::getenv("SH_DIRECTINPUT");
  return (m != nullptr && *m != '\0') ? m : "auto";
}
} // namespace

// Main thread, each event poll: acts on the probe's answer, or gives up on it after 3 s.
void directinput_probe_poll() noexcept {
  const auto st = static_cast<DiProbe>(g_diProbe.load());
  if (st == DiProbe::Running) {
    if (SDL_GetTicks() - g_diProbeStart > 3000) {
      g_diProbe = static_cast<int>(DiProbe::Done);
      Log.error("DirectInput no responde en 3 s (mando Bluetooth roto?): se juega sin DirectInput");
    }
    return;
  }
  if (st != DiProbe::Found)
    return;
  g_diProbe = static_cast<int>(DiProbe::Done);
  int sdl = 0;
  SDL_free(SDL_GetJoysticks(&sdl));
  const int di = g_diCount.load();
  Note("DirectInput: {} mandos, SDL sin DirectInput: {}", di, sdl);
  if (di > sdl) {
    constexpr SDL_InitFlags kFlags = SDL_INIT_HAPTIC | SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD | SDL_INIT_SENSOR;
    SDL_QuitSubSystem(kFlags);
    SDL_SetHint(SDL_HINT_JOYSTICK_DIRECTINPUT, "1");
    if (!SDL_InitSubSystem(kFlags))
      Log.error("Reinicio de mandos con DirectInput falló: {}", SDL_GetError());
  }
}
#else
void directinput_probe_poll() noexcept {}
#endif

// Steam Input: when Steam starts RecompLauncher with it on, Steam's environment tells SDL to hide the
// real pads (SDL_GAMECONTROLLER_IGNORE_DEVICES / _EXCEPT) and use Steam's virtual one. The game runs as
// the launcher's child, where that virtual pad may never show up: no pad at all (a DualSense not seen,
// report 190476). No pad 3 s after start with that filter set: the filter goes, pads are listed again.
namespace {
Uint64 g_steamFilterStart = 0;
bool g_steamFilterDone = false;
bool env_set(const char* name) {
  const char* v = SDL_getenv(name);
  return v != nullptr && *v != '\0';
}
} // namespace

void steam_filter_poll() noexcept {
  if (g_steamFilterDone)
    return;
#ifdef _WIN32
  const auto di = static_cast<DiProbe>(g_diProbe.load());
  if (di == DiProbe::Running || di == DiProbe::Found)
    return;  // DirectInput's restart (if any) first
#endif
  const Uint64 now = SDL_GetTicks();
  if (g_steamFilterStart == 0) {
    g_steamFilterStart = now;
    return;
  }
  if (now - g_steamFilterStart < 3000)
    return;
  g_steamFilterDone = true;
  if (!env_set(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES) && !env_set(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT))
    return;
  {
    std::lock_guard lock{g_GameControllersMutex};
    if (!g_GameControllers.empty())
      return;
  }
  Note("Ningun mando en 3 s con el filtro de Steam Input (SDL_GAMECONTROLLER_IGNORE_DEVICES): se quita y se "
           "buscan los mandos otra vez");
  SDL_SetHintWithPriority(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES, "", SDL_HINT_OVERRIDE);
  SDL_SetHintWithPriority(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT, "", SDL_HINT_OVERRIDE);
  constexpr SDL_InitFlags kFlags = SDL_INIT_HAPTIC | SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD | SDL_INIT_SENSOR;
  SDL_QuitSubSystem(kFlags);
  if (!SDL_InitSubSystem(kFlags))
    Log.error("Reinicio de mandos sin el filtro de Steam fallo: {}", SDL_GetError());
}

void initialize() noexcept {
#ifdef _WIN32
  if (std::getenv("SDL_JOYSTICK_DIRECTINPUT") == nullptr) {
    const std::string mode = di_mode();
    if (mode == "off" || mode == "0") {
      SDL_SetHint(SDL_HINT_JOYSTICK_DIRECTINPUT, "0");
    } else if (mode != "on" && mode != "1") {
      SDL_SetHint(SDL_HINT_JOYSTICK_DIRECTINPUT, "0");
      g_diProbeStart = SDL_GetTicks();
      g_diProbe = static_cast<int>(DiProbe::Running);
      std::thread(di_probe_thread).detach();  // may never return (the hang it guards against)
    }
  }
#endif
  /* Make sure we initialize everything input related now, this will automatically add all of the connected controllers
   * as expected */
  ASSERT(SDL_Init(SDL_INIT_HAPTIC | SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD | SDL_INIT_SENSOR),
         "Failed to initialize SDL subsystems: {}", SDL_GetError());
  const int v = SDL_GetVersion();
  Note("SDL {}.{}.{}; filtro de mandos de Steam Input: {}; mando virtual de Steam permitido: {}",
           SDL_VERSIONNUM_MAJOR(v), SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v),
           env_set(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES) || env_set(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT)
               ? "si"
               : "no",
           env_set("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD") ? "si" : "no");
}

struct MouseScrollStatus {
  float scrollX;
  float scrollY;
};

static MouseScrollStatus g_MouseStatus;

void set_mouse_scroll(const float scrollX, const float scrollY) noexcept {
  g_MouseStatus.scrollX = scrollX;
  g_MouseStatus.scrollY = scrollY;
}

void get_mouse_scroll(float* scrollX, float* scrollY) noexcept {
  *scrollX = g_MouseStatus.scrollX;
  *scrollY = g_MouseStatus.scrollY;
}

void shutdown() noexcept {
  // Upon shutdown we want to ensure all controllers are in a default state, so force all rumble supporting controllers
  // to shut off their rumble motors.
  for (const auto& controller : g_GameControllers) {
    if (!controller.second.m_hasRumble) {
      continue;
    }
    controller_rumble(controller.first, 0, 0, 0);
  }
  device::shutdown();
}
} // namespace aurora::input
