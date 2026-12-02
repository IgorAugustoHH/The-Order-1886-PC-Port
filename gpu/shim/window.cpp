// bbport: SDL3 window for the Vulkan swapchain (X11 or Wayland).
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <SDL3/SDL.h>
#include "common/assert.h"
#include "common/logging/log.h"
#include "sdl_window.h"
#include "bbport_overlay.h"
#include "bbport_settings.h"

// TOport: mouse look. While the game has the mouse (window focused, no menu or text entry),
// relative mode hides and holds the cursor and the motion is summed here for runtime_pad.c,
// which reads it as the right stick (bbgpu_mouse_take). BB_MOUSE=0 leaves the mouse alone.
namespace {
std::mutex mouse_mutex;
float mouse_dx = 0.0f, mouse_dy = 0.0f;
std::atomic<bool> mouse_held{false};
bool MouseEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("BB_MOUSE");
        return !(env && env[0] == '0');
    }();
    return enabled;
}

// TOport 0.2.0: the menu's display mode (BbSettings::display_mode), applied by the window
// thread: 0 a window at the chosen resolution, 1 fullscreen (borderless, desktop mode).
int applied_display_mode = -1;
int applied_screen_res = -1;

void ApplyDisplayMode(SDL_Window* window, int mode, int screen) {
    const int w = BbSettings::ScreenWidths[screen], h = BbSettings::ScreenHeights[screen];
    const SDL_DisplayID display = SDL_GetDisplayForWindow(window);
    if (mode == 0) {
        // Window: the chosen size, kept inside the screen's usable area.
        SDL_Rect usable{};
        int ww = w, wh = h;
        if (SDL_GetDisplayUsableBounds(display, &usable) && usable.w > 0 && usable.h > 0) {
            ww = std::min(w, usable.w);
            wh = std::min(h, usable.h);
        }
        SDL_SetWindowFullscreen(window, false);
        SDL_SetWindowBordered(window, true);
        SDL_SetWindowSize(window, ww, wh);
        SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        std::printf("Window: window %dx%d (chosen %dx%d)\n", ww, wh, w, h);
    } else {
        // As the Zelda 64 recompilations: fullscreen is the desktop's own mode (nullptr, i.e.
        // borderless), never a video mode change. Exclusive mode left the desktop at its mode
        // when the game ended through a restart (Linux Mint stuck at 4K).
        SDL_SetWindowFullscreenMode(window, nullptr);
        SDL_SetWindowFullscreen(window, true);
        std::printf("Window: fullscreen (borderless) at the desktop resolution (image %dx%d)\n", w, h);
    }
    SDL_SyncWindow(window);
    std::fflush(stdout);
}
} // namespace

extern "C" int bbgpu_mouse_take(float* dx, float* dy, uint32_t* buttons) {
    std::scoped_lock lock{mouse_mutex};
    *dx = mouse_dx;
    *dy = mouse_dy;
    mouse_dx = mouse_dy = 0.0f;
    if (!mouse_held.load(std::memory_order_relaxed)) {
        *buttons = 0;
        return 0;
    }
    *buttons = SDL_GetMouseState(nullptr, nullptr);
    return 1;
}

namespace Frontend {

WindowSDL::WindowSDL(s32 width_, s32 height_, const char* title) : width{width_}, height{height_} {
    // TOport test: BB_WINDOW_SIZE=WxH opens the window at that size (e.g. a 21:9 window).
    if (const char* size = std::getenv("BB_WINDOW_SIZE")) {
        s32 w = 0, h = 0;
        if (std::sscanf(size, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
            width_ = w;
            height_ = h;
        }
    }
    // Gamepads are sampled by runtime_pad.c; their events are pumped here with the window's.
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        UNREACHABLE_MSG("Failed to initialize SDL video: {}", SDL_GetError());
    }
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title);
    // TOport test: BB_WINDOW_POS=X,Y places it on the desktop (e.g. a 21:9 window across two
    // monitors) and BB_WINDOW_BORDERLESS=1 drops the title bar.
    s32 pos_x = SDL_WINDOWPOS_CENTERED, pos_y = SDL_WINDOWPOS_CENTERED;
    if (const char* pos = std::getenv("BB_WINDOW_POS")) {
        std::sscanf(pos, "%d,%d", &pos_x, &pos_y);
    }
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, pos_x);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, pos_y);
    if (const char* borderless = std::getenv("BB_WINDOW_BORDERLESS"); borderless && borderless[0] == '1') {
        SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN, true);
    }
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, width_);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, height_);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, true);
    const char* fullscreen = std::getenv("BB_FULLSCREEN");
    // BB_FULLSCREEN: 1 borderless fullscreen (desktop mode), 2 exclusive fullscreen at the
    // display mode closest to the game's size (as shadPS4's "Exclusive" mode).
    // TOport 0.2.0: as Longshot, fullscreen is always the desktop's (borderless): "2"
    // (the old exclusive mode) opens borderless too; the monitor's video mode never changes.
    const bool exclusive = false;
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN,
                           fullscreen && (fullscreen[0] == '1' || fullscreen[0] == '2'));
    base_title = title;
    window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    ASSERT_MSG(window, "Failed to create window: {}", SDL_GetError());
    if (exclusive) {
        SDL_DisplayMode mode{};
        const SDL_DisplayID display = SDL_GetDisplayForWindow(window);
        if (SDL_GetClosestFullscreenDisplayMode(display, width_, height_, 0.0f, true, &mode) &&
            SDL_SetWindowFullscreenMode(window, &mode)) {
            std::printf("Window: exclusive fullscreen %dx%d @ %.2f Hz\n", mode.w, mode.h,
                        mode.refresh_rate);
        } else {
            std::printf("Window: exclusive mode unavailable (%s); borderless fullscreen\n",
                        SDL_GetError());
        }
        SDL_SetWindowFullscreen(window, true);
        SDL_SyncWindow(window);
    }

    // TOport 0.2.0: the mode and size from bbport.ini (display_mode, screen_res) are applied by
    // the first PollEvents (window size, exclusive video mode); borderless already fits.
    applied_display_mode = fullscreen && (fullscreen[0] == '1' || fullscreen[0] == '2') ? 1 : 0;
    applied_screen_res = applied_display_mode == 1 ? BbSettings::Get().screen_res.load() : -1;

    const char* driver = SDL_GetCurrentVideoDriver();
    const SDL_PropertiesID wp = SDL_GetWindowProperties(window);
#ifdef _WIN32
    if (driver && !std::strcmp(driver, "windows")) {
        window_info.type = WindowSystemType::Windows;
        window_info.render_surface = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    } else
#endif
    if (driver && !std::strcmp(driver, "x11")) {
        window_info.type = WindowSystemType::X11;
        window_info.display_connection = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
        window_info.render_surface = reinterpret_cast<void*>(SDL_GetNumberProperty(wp, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    } else if (driver && !std::strcmp(driver, "wayland")) {
        window_info.type = WindowSystemType::Wayland;
        window_info.display_connection = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
        window_info.render_surface = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
    } else {
        UNREACHABLE_MSG("Unsupported SDL video driver {}", driver ? driver : "(none)");
    }
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    width = w;
    height = h;
    LOG_INFO(Frontend, "Window {}x{} on {}", w, h, driver);
}

WindowSDL::~WindowSDL() {
    SDL_DestroyWindow(window);
}

void WindowSDL::BeginTextInput(const std::string& initial, const std::string& prompt) {
    std::scoped_lock lock{text_mutex};
    text = initial;
    text_prompt = prompt;
    text_state = 0;
    text_requested = true;
}

int WindowSDL::PollTextInput(std::string& out) {
    std::scoped_lock lock{text_mutex};
    out = text;
    return text_state;
}

void WindowSDL::UpdateTextTitle() {
    const std::string title = text_active ? base_title + " \u2014 " + text_prompt + ": " + text + "_  (Enter = OK, Esc = cancel)"
                                          : base_title;
    SDL_SetWindowTitle(window, title.c_str());
    BbOverlay::SetTextEntry(text_active, text_prompt, text);
}

bool WindowSDL::PollEvents() {
    {
        std::scoped_lock lock{text_mutex};
        if (text_requested) { // SDL text input must be toggled from the window thread
            text_requested = false;
            text_active = true;
            SDL_StartTextInput(window);
            UpdateTextTitle();
        }
    }
    if (!text_active) {
        BbOverlay::UpdateTextInput(window);
    }
    {
        const auto& settings = BbSettings::Get();
        const int mode = settings.display_mode.load();
        const int screen = std::clamp(settings.screen_res.load(), 0, BbSettings::ScreenCount - 1);
        // Borderless keeps the desktop resolution: only the mode change matters there.
        if (mode != applied_display_mode || (mode != 1 && screen != applied_screen_res)) {
            applied_display_mode = mode;
            applied_screen_res = screen;
            ApplyDisplayMode(window, mode, screen);
        }
    }
    if (MouseEnabled()) {
        const bool focused = (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0;
        const bool hold = focused && !text_active && !BbOverlay::CapturesInput();
        if (hold != mouse_held.load(std::memory_order_relaxed)) {
            SDL_SetWindowRelativeMouseMode(window, hold);
            mouse_held.store(hold, std::memory_order_relaxed);
            std::scoped_lock lock{mouse_mutex};
            mouse_dx = mouse_dy = 0.0f;
        }
    }
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_MOUSE_MOTION && mouse_held.load(std::memory_order_relaxed)) {
            std::scoped_lock lock{mouse_mutex};
            mouse_dx += event.motion.xrel;
            mouse_dy += event.motion.yrel;
        }
        if (text_active && (event.type == SDL_EVENT_TEXT_INPUT || event.type == SDL_EVENT_KEY_DOWN)) {
            std::scoped_lock lock{text_mutex};
            if (event.type == SDL_EVENT_TEXT_INPUT) {
                text += event.text.text;
            } else if (event.key.key == SDLK_BACKSPACE && !text.empty()) {
                size_t cut = text.size() - 1; // drop one UTF-8 code point
                while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
                text.erase(cut);
            } else if (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER || event.key.key == SDLK_ESCAPE) {
                text_state = event.key.key == SDLK_ESCAPE ? 2 : 1;
                text_active = false;
                SDL_StopTextInput(window);
            }
            UpdateTextTitle();
            continue;
        }
        // The controller finishes the text dialog too: Cross (A) accepts, Circle (B) cancels.
        if (text_active && event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
            (event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH ||
             event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST)) {
            std::scoped_lock lock{text_mutex};
            text_state = event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH ? 1 : 2;
            text_active = false;
            SDL_StopTextInput(window);
            UpdateTextTitle();
            continue;
        }
        if (BbOverlay::HandleEvent(event)) {
            continue;
        }
        switch (event.type) {
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED: {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(window, &w, &h);
            width = w;
            height = h;
            break;
        }
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            is_open = false;
            break;
        default:
            break;
        }
    }
    return is_open;
}

} // namespace Frontend
