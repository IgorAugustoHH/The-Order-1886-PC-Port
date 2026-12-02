// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_overlay.h"

#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>

#include <SDL3/SDL.h>
#include "bbport_settings.h"
#include "imgui.h"
#include "imgui_impl_vulkan.h"
#include "imgui_internal.h"
#include <algorithm>
#include <cstdarg>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

// DejaVu Sans (Cyrillic), embedded (third_party/fonts, Bitstream Vera license).
#ifdef _WIN32
asm(".section .rdata,\"dr\"\n"
    ".balign 16\n"
    ".global bb_font_ttf\n"
    "bb_font_ttf:\n"
    ".incbin \"" BB_FONT_PATH "\"\n"
    ".global bb_font_ttf_end\n"
    "bb_font_ttf_end:\n"
    ".text\n");
#else
asm(".section .rodata\n"
    ".balign 16\n"
    ".hidden bb_font_ttf\n"
    ".global bb_font_ttf\n"
    "bb_font_ttf:\n"
    ".incbin \"" BB_FONT_PATH "\"\n"
    ".hidden bb_font_ttf_end\n"
    ".global bb_font_ttf_end\n"
    "bb_font_ttf_end:\n"
    ".previous\n");
#endif
extern "C" const unsigned char bb_font_ttf[];
extern "C" const unsigned char bb_font_ttf_end[];

extern "C" void runtime_restart(void); // bb-probe (probe.c)

namespace BbOverlay {

namespace {

std::mutex imgui_mutex; // the ImGui context: window thread (input) and present thread
bool initialized = false;
std::atomic<bool> menu_open{false};
bool dirty = false; // settings changed while open: saved on close
// The game's text dialog (SetTextEntry), guarded by imgui_mutex.
bool text_entry_active = false;
std::string text_entry_prompt, text_entry_text;
float base_scale = 1.0f;

// Present rate for the FPS counter.
std::chrono::steady_clock::time_point last_present{};
float frame_ms_avg = 0.0f;
// TOport 0.2.0: the full overlay's frame-time graph and the GPU's name.
constexpr int GraphSize = 160;
float frame_ms_ring[GraphSize] = {};
int frame_ms_next = 0;
std::string gpu_name;

// TOport 0.2.0: the controller opens the menu with Select + Start pressed together (the game
// uses each of them alone: touchpad/photo mode and pause).
std::atomic<bool> pad_back{false}, pad_start{false};
std::atomic<long long> pad_combo_since{0}; ///< steady_clock ns when both went down, 0 = not
std::atomic<bool> pad_combo_used{false};   ///< opened once; both must be released first
std::atomic<bool> menu_opened_by_pad{false};
// Insert/Esc/B while open: the menu decides (the restart question first).
std::atomic<bool> close_requested{false};
std::atomic<int> exit_code{0};

/// Restart/Quit: closes the window as the player would (SDL_EVENT_QUIT); the window thread
/// ends the process with this code (75: run.py starts the game again).
void RequestExit(int code) {
    exit_code = code;
    SDL_Event quit{};
    quit.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&quit);
}

long long NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void SetOpen(bool value) {
    if (menu_open.exchange(value) == value) {
        return;
    }
    std::printf("Overlay: menu %s\n", value ? "opened" : "closed");
    std::fflush(stdout);
    ImGui::GetIO().MouseDrawCursor = value;
    // TOport 0.2.0: keys and buttons released while the menu was closed never reach ImGui
    // (HandleEvent gives them to the game), so ImGui kept them "held": B/Circle, pressed to
    // close the menu and released after, closed it again on every later opening.
    if (value) {
        ImGui::GetIO().ClearInputKeys();
    }
    if (!value && dirty) {
        dirty = false;
        BbSettings::Save();
    }
}

ImGuiKey KeyFromSdl(SDL_Keycode key) {
    switch (key) {
    case SDLK_TAB: return ImGuiKey_Tab;
    case SDLK_LEFT: return ImGuiKey_LeftArrow;
    case SDLK_RIGHT: return ImGuiKey_RightArrow;
    case SDLK_UP: return ImGuiKey_UpArrow;
    case SDLK_DOWN: return ImGuiKey_DownArrow;
    case SDLK_PAGEUP: return ImGuiKey_PageUp;
    case SDLK_PAGEDOWN: return ImGuiKey_PageDown;
    case SDLK_HOME: return ImGuiKey_Home;
    case SDLK_END: return ImGuiKey_End;
    case SDLK_DELETE: return ImGuiKey_Delete;
    case SDLK_BACKSPACE: return ImGuiKey_Backspace;
    case SDLK_SPACE: return ImGuiKey_Space;
    case SDLK_RETURN: return ImGuiKey_Enter;
    case SDLK_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDLK_ESCAPE: return ImGuiKey_Escape;
    case SDLK_LCTRL: return ImGuiKey_LeftCtrl;
    case SDLK_RCTRL: return ImGuiKey_RightCtrl;
    case SDLK_LSHIFT: return ImGuiKey_LeftShift;
    case SDLK_RSHIFT: return ImGuiKey_RightShift;
    case SDLK_LALT: return ImGuiKey_LeftAlt;
    case SDLK_RALT: return ImGuiKey_RightAlt;
    // TOport menu: Q/E switch tabs, R applies and restarts.
    case SDLK_Q: return ImGuiKey_Q;
    case SDLK_E: return ImGuiKey_E;
    case SDLK_R: return ImGuiKey_R;
    default: return ImGuiKey_None;
    }
}

ImGuiKey KeyFromGamepad(u8 button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return ImGuiKey_GamepadFaceDown;
    case SDL_GAMEPAD_BUTTON_EAST: return ImGuiKey_GamepadFaceRight;
    case SDL_GAMEPAD_BUTTON_WEST: return ImGuiKey_GamepadFaceLeft;
    case SDL_GAMEPAD_BUTTON_NORTH: return ImGuiKey_GamepadFaceUp;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ImGuiKey_GamepadL1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ImGuiKey_GamepadR1;
    case SDL_GAMEPAD_BUTTON_START: return ImGuiKey_GamepadStart;
    case SDL_GAMEPAD_BUTTON_BACK: return ImGuiKey_GamepadBack;
    default: return ImGuiKey_None;
    }
}

float PixelDensity(SDL_WindowID id) {
    SDL_Window* window = SDL_GetWindowFromID(id);
    const float density = window ? SDL_GetWindowPixelDensity(window) : 1.0f;
    return density > 0.0f ? density : 1.0f;
}

// TOport 0.2.0: the settings menu in the Longshot ports' layout (its Insert menu: a header with
// the tabs between Q and E, rows of "label | < value >" on the left, a help card on the right,
// the keys in the footer), in blue. Rows that take a restart are tagged while they differ from
// what the game started with; closing the menu then asks "Restart now / Later" (Longshot's
// menu_restart.h): Later keeps the saved settings for the next start and is not asked again
// for the same values. Restart and Quit close the window as the player would (run.py starts
// the game again for a restart).

/// TOport: the menu in the language chosen in the launcher or in the menu (ui_language).
const char* L(const char* pt, const char* en) {
    return BbSettings::Get().ui_english.load() ? en : pt;
}

namespace Ui {

constexpr ImU32 Backdrop = IM_COL32(9, 11, 16, 252);
constexpr ImU32 HeaderBg = IM_COL32(19, 22, 30, 255);
constexpr ImU32 Line = IM_COL32(40, 45, 60, 255);
constexpr ImU32 LabelCell = IM_COL32(25, 28, 38, 255);
constexpr ImU32 LabelCellSel = IM_COL32(36, 44, 68, 255);
constexpr ImU32 ValueCell = IM_COL32(20, 23, 32, 255);
constexpr ImU32 CellBorder = IM_COL32(46, 51, 68, 255);
constexpr ImU32 Accent = IM_COL32(122, 162, 247, 255);
constexpr ImU32 AccentDim = IM_COL32(74, 98, 152, 255);
constexpr ImU32 Ivory = IM_COL32(232, 234, 240, 255);
constexpr ImU32 Muted = IM_COL32(150, 156, 172, 255);
constexpr ImU32 Faint = IM_COL32(92, 98, 116, 255);
constexpr ImU32 Ink = IM_COL32(10, 14, 26, 255);
constexpr ImU32 Segment = IM_COL32(48, 54, 74, 255);
constexpr ImU32 Card = IM_COL32(21, 24, 33, 255);
constexpr ImU32 Warn = IM_COL32(240, 150, 110, 255);
constexpr ImU32 KeyCap = IM_COL32(218, 222, 234, 255);

struct Option {
    int value;
    std::string text;
};

enum class Kind { Select, Pair, Slider, Action };

struct Row {
    std::string section;
    std::string label, desc, note;
    Kind kind = Kind::Select;
    bool restart = false; ///< takes a restart
    int start = 0;        ///< the value the game started with (restart rows)
    std::vector<Option> options;
    int current = 0;
    std::function<void(int)> set;
    int action = 0; ///< Action rows: 1 restart, 2 quit
};

int tab = 0;
int selected[3] = {0, 0, 0};
/// The selected row's name per tab: rows that appear above it (Sharpness and Upscaler when the
/// upscale turns on) keep the selection on the same row instead of the same position.
std::string selected_label[3];
float scroll[3] = {0.0f, 0.0f, 0.0f};
bool pad_hints = false;
// The restart question (closing the menu with rows pending).
bool prompt = false;
int prompt_choice = 0; ///< 0 Later, 1 Restart now
bool later = false;
std::vector<int> declined;
std::string prompt_names;
// Action rows: armed by a first press, done by a second within 3 seconds.
int armed_action = 0;
std::chrono::steady_clock::time_point armed_at{};

std::string Fmt(const char* format, ...) {
    char buf[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);
    return buf;
}

bool Fsr4Assets() {
    static const bool present = [] {
        const char* dir = std::getenv("BB_FSR4_DIR");
        const std::string base = dir && dir[0] ? dir : "fsr4_shaders";
        FILE* f = std::fopen((base + "/fsr4_model_v07_i8_native_shader_manifest.json").c_str(), "rb");
        if (f) {
            std::fclose(f);
        }
        return f != nullptr;
    }();
    return present;
}

bool Fsr4Usable() {
    return BbSettings::Get().fsr4_supported.load() && Fsr4Assets();
}

const char* AaName(int mode) {
    switch (mode) {
    case BbSettings::OrderAaGame: return L("TAA original do jogo", "The game's original TAA");
    case BbSettings::OrderAaDlaa: return "DLSS DLAA";
    case BbSettings::OrderAaQuality: return L("DLSS Qualidade", "DLSS Quality");
    case BbSettings::OrderAaBalanced: return L("DLSS Equilibrado", "DLSS Balanced");
    case BbSettings::OrderAaPerformance: return L("DLSS Desempenho", "DLSS Performance");
    case BbSettings::OrderAaUltra: return L("DLSS Ultra Desempenho", "DLSS Ultra Performance");
    case BbSettings::OrderAaFsr4: return L("FSR 4 Nativo (AA)", "FSR 4 Native (AA)");
    case BbSettings::OrderAaFsr4Quality: return L("FSR 4 Qualidade", "FSR 4 Quality");
    case BbSettings::OrderAaFsr4Balanced: return L("FSR 4 Equilibrado", "FSR 4 Balanced");
    case BbSettings::OrderAaFsr4Performance: return L("FSR 4 Desempenho", "FSR 4 Performance");
    case BbSettings::OrderAaFsr4Ultra: return L("FSR 4 Ultra Desempenho", "FSR 4 Ultra Performance");
    default: return "?";
    }
}

bool ActionArmed(int action) {
    return armed_action == action &&
           std::chrono::steady_clock::now() - armed_at < std::chrono::seconds(3);
}

Row Pair(const char* section, const char* label, bool on, const char* off_text, const char* on_text) {
    Row r;
    r.section = section ? section : "";
    r.label = label;
    r.kind = Kind::Pair;
    r.options = {{0, off_text}, {1, on_text}};
    r.current = on ? 1 : 0;
    return r;
}

std::vector<Row> GraphicsRows() {
    auto& s = BbSettings::Get();
    std::vector<Row> rows;
    const int aa = s.order_aa.load();
    const bool upscale = s.order_output.load() != 1080;

    Row mode;
    mode.section = L("Anti-aliasing", "Anti-aliasing");
    mode.label = L("Modo", "Mode");
    mode.restart = true;
    mode.start = s.startup_order_aa;
    if (!upscale) {
        mode.options.push_back({BbSettings::OrderAaGame, AaName(BbSettings::OrderAaGame)});
        const bool dlss = s.dlss_supported.load();
        for (int m = BbSettings::OrderAaDlaa; m <= BbSettings::OrderAaUltra; ++m) {
            if (dlss || m == aa) mode.options.push_back({m, AaName(m)});
        }
        const bool fsr4 = Fsr4Usable();
        for (int m = BbSettings::OrderAaFsr4; m <= BbSettings::OrderAaFsr4Ultra; ++m) {
            if (fsr4 || m == aa) mode.options.push_back({m, AaName(m)});
        }
        mode.current = aa;
        mode.desc = L("Quem faz a suavização temporal. TAA original: a do próprio jogo. FSR 4 (AMD "
                      "RX 7000/9000 e placas com INT8) e DLSS (NVIDIA RTX) substituem a do jogo; "
                      "abaixo do modo nativo a cena é desenhada menor e reconstruída, com mais FPS.",
                      "What smooths the picture over time. Original TAA: the game's own. FSR 4 (AMD "
                      "RX 7000/9000 and GPUs with INT8) and DLSS (NVIDIA RTX) replace it; below the "
                      "native mode the scene is drawn smaller and reconstructed, for more FPS.");
        if (BbSettings::IsOrderDlss(aa) && !s.dlss_supported.load()) {
            mode.note = L("Esta placa não tem DLSS: o jogo usa o TAA original.",
                          "This GPU has no DLSS: the game uses its original TAA.");
        } else if (BbSettings::IsOrderFsr4(aa) && !Fsr4Usable()) {
            mode.note = L("Esta placa ou este pacote não rodam o FSR 4: o jogo usa o TAA original.",
                          "This GPU or package cannot run FSR 4: the game uses its original TAA.");
        }
    } else {
        mode.options = {{BbSettings::OrderAaGame, L("TAA do jogo + upscale", "Game TAA + upscale")},
                        {BbSettings::OrderAaDlaa, L("Pelo upscaler", "By the upscaler")}};
        mode.current = aa == BbSettings::OrderAaGame ? BbSettings::OrderAaGame : BbSettings::OrderAaDlaa;
        mode.desc = L("Com o upscale ligado: TAA do jogo + upscale (recomendado) roda o TAA original "
                      "antes da ampliação. Pelo upscaler: ele também faz a suavização (experimental).",
                      "With upscaling on: Game TAA + upscale (recommended) runs the original TAA "
                      "before upscaling. By the upscaler: it also does the anti-aliasing "
                      "(experimental).");
    }
    mode.set = [&s](int v) { s.order_aa.store(v); };
    rows.push_back(std::move(mode));

    if (BbSettings::IsOrderFsr4(aa) || upscale) {
        Row sharp;
        sharp.label = L("Nitidez", "Sharpness");
        sharp.kind = Kind::Slider;
        for (int p = 0; p <= 100; p += 5) sharp.options.push_back({p, Fmt("%d%%", p)});
        const int now = s.sharpen.load() ? int(s.sharpness.load() * 100.0f + 0.5f) : 0;
        sharp.current = std::clamp((now + 2) / 5 * 5, 0, 100);
        sharp.desc = L("Realce de bordas depois do FSR 4 ou do upscale. Vale na hora.",
                       "Edge sharpening after FSR 4 or the upscale. Applies immediately.");
        sharp.set = [&s](int v) {
            s.sharpness.store(float(v) / 100.0f);
            s.sharpen.store(v > 0);
        };
        rows.push_back(std::move(sharp));
    }

    Row res;
    res.section = L("Imagem do jogo", "Game image");
    res.label = L("Resolução do jogo", "Game resolution");
    res.restart = true;
    res.start = s.startup_order_resolution;
    res.options = {{800, L("Original do PS4 (2.40:1)", "PS4 original (2.40:1)")},
                   {1080, "1920 x 1080 (16:9)"},
                   {720, "1280 x 720 (16:9)"}};
    res.current = s.order_resolution.load();
    res.desc = L("A imagem que o jogo renderiza, a base do upscale. Original: a cena do PS4 em "
                 "2.40:1 com faixas pretas e a iluminação correta. As opções 16:9 usam os patches "
                 "do illusion0001 do executável do dump; o autor avisa que 1080p em 16:9 tem "
                 "problemas visuais.",
                 "The image the game renders, the base of the upscale. Original: the PS4 scene at "
                 "2.40:1 with black bars and correct lighting. The 16:9 options use illusion0001's "
                 "patches from the dump's executable; their author warns that 1080p at 16:9 has "
                 "visual issues.");
    res.set = [&s](int v) { s.order_resolution.store(v); };
    rows.push_back(std::move(res));

    if (s.order_resolution.load() == 800) {
        Row wide = Pair(nullptr, L("Ultrawide 21:9", "Ultrawide 21:9"), s.order_ultrawide.load(),
                        L("Desligado", "Off"), L("Ligado", "On"));
        wide.restart = true;
        wide.start = s.startup_order_ultrawide ? 1 : 0;
        wide.desc = L("Experimental: a câmera do PS4 na proporção do monitor (até 2.40:1), sem as "
                      "faixas pretas. Só com monitor mais largo que 16:9.",
                      "Experimental: the PS4 camera at the monitor's aspect (up to 2.40:1), without "
                      "the black bars. Only with a monitor wider than 16:9.");
        wide.set = [&s](int v) { s.order_ultrawide.store(v != 0); };
        rows.push_back(std::move(wide));
    }

    Row up;
    up.section = L("Upscale", "Upscaling");
    up.label = L("Upscale", "Upscale");
    up.restart = true;
    up.start = s.startup_order_output;
    up.options = {{1080, L("Desligado", "Off")}, {1440, "2560 x 1440"}, {2160, "3840 x 2160 (4K)"}};
    up.current = s.order_output.load();
    up.desc = L("Amplia a imagem do jogo escolhida acima (Original, 1080p ou 720p) para 1440p ou "
                "4K com o upscaler abaixo; a interface é desenhada no tamanho ampliado. Para "
                "monitores 1440p e 4K.",
                "Upscales the game image chosen above (Original, 1080p or 720p) to 1440p or 4K "
                "with the upscaler below; the interface is drawn at the upscaled size. For 1440p "
                "and 4K monitors.");
    up.set = [&s](int v) {
        if (s.order_output.load() == 1080 && v != 1080) {
            s.order_aa.store(BbSettings::OrderAaGame); // the recommended AA with upscaling
        }
        s.order_output.store(v);
    };
    rows.push_back(std::move(up));

    if (upscale) {
        Row which;
        which.label = L("Upscaler", "Upscaler");
        which.restart = true;
        which.start = s.startup_order_upscaler;
        const int current = s.order_upscaler.load();
        if (s.dlss_supported.load() || current == BbSettings::UpscalerDlss)
            which.options.push_back({BbSettings::UpscalerDlss, "NVIDIA DLSS"});
        if (Fsr4Usable() || current == BbSettings::UpscalerFsr4)
            which.options.push_back({BbSettings::UpscalerFsr4, "AMD FSR 4"});
        which.options.push_back({BbSettings::UpscalerFsr3, "AMD FSR 3.1"});
        which.options.push_back({BbSettings::UpscalerOff, L("Simples (linear)", "Simple (linear)")});
        which.current = current;
        which.desc = L("Quem amplia: DLSS (NVIDIA RTX), FSR 4 (AMD com INT8), FSR 3.1 (qualquer "
                       "placa) ou ampliação linear.",
                       "What upscales: DLSS (NVIDIA RTX), FSR 4 (AMD with INT8), FSR 3.1 (any GPU) "
                       "or linear scaling.");
        which.set = [&s](int v) { s.order_upscaler.store(v); };
        rows.push_back(std::move(which));
    }

    Row display = Pair(L("Tela", "Screen"), L("Tela cheia", "Fullscreen"),
                       s.display_mode.load() != 0, L("Desligada", "Off"), L("Ligada", "On"));
    display.desc = L("Ligada: ocupa o monitor na resolução da área de trabalho, sem trocar o modo "
                     "de vídeo (sem borda). Desligada: uma janela do tamanho abaixo. Vale na hora.",
                     "On: fills the monitor at the desktop resolution without changing its video "
                     "mode (borderless). Off: a window of the size below. Applies immediately.");
    display.set = [&s](int v) { s.display_mode.store(v ? 1 : 0); };
    rows.push_back(std::move(display));

    Row win;
    win.label = L("Tamanho da janela", "Window size");
    win.options = {{0, "1600 x 900"}, {1, "1920 x 1080"}, {2, "2560 x 1440"}, {3, "3840 x 2160"}};
    win.current = s.screen_res.load();
    win.desc = L("O tamanho da janela com a tela cheia desligada (limitado ao monitor). Vale na "
                 "hora. Não muda a imagem do jogo nem o upscale.",
                 "The window's size with fullscreen off (kept inside the monitor). Applies "
                 "immediately. It does not change the game image or the upscale.");
    win.set = [&s](int v) { s.screen_res.store(v); };
    rows.push_back(std::move(win));
    return rows;
}

std::vector<Row> PerformanceRows() {
    auto& s = BbSettings::Get();
    std::vector<Row> rows;
    Row fps;
    fps.section = L("Taxa de quadros", "Frame rate");
    fps.label = L("Limite de FPS", "Frame rate cap");
    fps.options = {{30, "30"}, {60, "60"}, {90, "90"}, {120, "120"}};
    fps.current = int(s.fps_limit.load());
    fps.desc = L("Vale na hora; F9 também alterna. Algumas cutscenes foram feitas para 30 FPS.",
                 "Applies immediately; F9 cycles it too. Some cutscenes were made for 30 FPS.");
    fps.set = [&s](int v) { s.fps_limit.store(unsigned(v)); };
    rows.push_back(std::move(fps));

    Row fast = Pair(L("Carregamento", "Loading"), L("Carregamento acelerado", "Fast loading"),
                    s.fast_loading.load(), L("Desligado", "Off"), L("Ligado", "On"));
    fast.restart = true;
    fast.start = s.startup_fast_loading ? 1 : 0;
    fast.desc = L("Filas de compute e de leitura sem esperas desnecessárias: recursos e iluminação "
                  "chegam mais rápido.",
                  "Compute and read queues without needless waits: resources and lighting arrive "
                  "faster.");
    fast.set = [&s](int v) { s.fast_loading.store(v != 0); };
    rows.push_back(std::move(fast));

    Row preload = Pair(nullptr, L("Pré-carregar shaders", "Preload shaders"),
                       s.preload_shaders.load(), L("Desligado", "Off"), L("Ligado", "On"));
    preload.restart = true;
    preload.start = s.startup_preload_shaders ? 1 : 0;
    preload.desc = L("Monta antes de abrir os shaders das duas últimas sessões: menos travadas, "
                     "abertura um pouco mais lenta.",
                     "Builds the last two sessions' shaders before the game opens: fewer stutters, "
                     "a slightly slower start.");
    preload.set = [&s](int v) { s.preload_shaders.store(v != 0); };
    rows.push_back(std::move(preload));

    Row overlay;
    overlay.section = L("Sobreposição", "Overlay");
    overlay.label = L("Contador de desempenho", "Performance counter");
    overlay.options = {{0, L("Desligado", "Off")}, {1, "FPS"}, {2, L("Completo", "Full")}};
    overlay.current = !s.show_fps.load() ? 0 : s.overlay_detail.load() ? 2 : 1;
    overlay.desc = L("FPS: uma linha no canto. Completo: FPS, gráfico do tempo de quadro, placa e "
                     "modo de imagem. Vale na hora.",
                     "FPS: one line in the corner. Full: FPS, a frame-time graph, the GPU and the "
                     "image mode. Applies immediately.");
    overlay.set = [&s](int v) {
        s.show_fps.store(v != 0);
        s.overlay_detail.store(v == 2);
    };
    rows.push_back(std::move(overlay));
    return rows;
}

std::vector<Row> GameRows() {
    auto& s = BbSettings::Get();
    std::vector<Row> rows;
    Row lang;
    lang.section = L("Idioma", "Language");
    lang.label = L("Idioma do jogo", "Game language");
    lang.restart = true;
    lang.start = s.startup_game_language;
    for (const auto& language : BbSettings::GameLanguages) {
        lang.options.push_back({language.code, language.name});
    }
    lang.current = s.game_language.load();
    lang.desc = L("O idioma do sistema informado ao jogo: textos e áudio que o disco tiver.",
                  "The system language given to the game: the text and audio on the disc.");
    lang.set = [&s](int v) { s.game_language.store(v); };
    rows.push_back(std::move(lang));

    Row ui = Pair(nullptr, L("Idioma do menu", "Menu language"), s.ui_english.load(), "Português",
                  "English");
    ui.desc = L("O idioma deste menu e da tela de carregamento. Vale na hora.",
                "The language of this menu and of the loading screen. Applies immediately.");
    ui.set = [&s](int v) { s.ui_english.store(v != 0); };
    rows.push_back(std::move(ui));

    Row photo = Pair(L("Câmera", "Camera"), L("Câmera livre nas cutscenes", "Free camera in cutscenes"),
                     s.photo_camera.load(), L("Desligada", "Off"), L("Ligada", "On"));
    photo.restart = true;
    photo.start = s.startup_photo_camera ? 1 : 0;
    photo.desc = L("Libera a câmera do modo foto durante as cutscenes.",
                   "Unlocks the photo mode camera during cutscenes.");
    photo.set = [&s](int v) { s.photo_camera.store(v != 0); };
    rows.push_back(std::move(photo));

    Row restart;
    restart.section = L("Sessão", "Session");
    restart.label = L("Reiniciar o jogo", "Restart the game");
    restart.kind = Kind::Action;
    restart.action = 1;
    restart.desc = L("Começa o jogo de novo com as configurações salvas. Salve seu progresso antes. "
                     "Aperte Enter ou A duas vezes para reiniciar. Esc ou B cancela.",
                     "Starts the game again with the saved settings. Save your progress first. "
                     "Press Enter or A twice to restart. Esc or B cancels.");
    rows.push_back(std::move(restart));

    Row quit;
    quit.label = L("Sair do jogo", "Quit the game");
    quit.kind = Kind::Action;
    quit.action = 2;
    quit.desc = L("Salve seu progresso antes. Aperte Enter ou A duas vezes para sair. Esc ou B "
                  "cancela.",
                  "Save your progress first. Press Enter or A twice to quit. Esc or B cancels.");
    rows.push_back(std::move(quit));
    return rows;
}

std::vector<Row> TabRows(int t) {
    return t == 0 ? GraphicsRows() : t == 1 ? PerformanceRows() : GameRows();
}

const char* TabName(int t) {
    switch (t) {
    case 0: return L("Gráficos", "Graphics");
    case 1: return L("Desempenho", "Performance");
    default: return L("Jogo", "Game");
    }
}

/// The restart rows of every tab whose value differs from the start: their names, and their
/// current values (what "Later" remembers).
std::vector<int> RestartValues(std::string* names) {
    std::vector<int> values;
    for (int t = 0; t < 3; ++t) {
        for (const Row& row : TabRows(t)) {
            if (!row.restart) continue;
            values.push_back(row.current);
            if (names && row.current != row.start) {
                if (!names->empty()) *names += ", ";
                *names += row.label;
            }
        }
    }
    return values;
}

/// Saves the settings and closes the window as the player would; run.py starts the game
/// again when the code is the restart's.
void EndSession(int code) {
    BbSettings::Save();
    std::printf("Overlay: %s (menu)\n", code == 75 ? "restart the game" : "quit the game");
    std::fflush(stdout);
    RequestExit(code);
}

void Activate(Row& row, int direction) {
    if (row.kind == Kind::Action) {
        if (ActionArmed(row.action)) {
            EndSession(row.action == 1 ? 75 : 0);
            return;
        }
        armed_action = row.action;
        armed_at = std::chrono::steady_clock::now();
        return;
    }
    if (row.options.empty()) return;
    int index = 0;
    for (size_t i = 0; i < row.options.size(); ++i) {
        if (row.options[i].value == row.current) index = int(i);
    }
    const int n = int(row.options.size());
    index = row.kind == Kind::Slider ? std::clamp(index + direction, 0, n - 1)
                                     : ((index + direction) % n + n) % n;
    row.set(row.options[index].value);
    row.current = row.options[index].value;
    std::printf("Overlay: %s -> %s\n", row.label.c_str(), row.options[index].text.c_str());
    dirty = true;
}

struct Painter {
    ImDrawList* draw;
    ImFont* font;
    float s;
    float Text(ImVec2 pos, float px, ImU32 color, const char* text, float wrap = 0.0f) const {
        draw->AddText(font, px * s, pos, color, text, nullptr, wrap);
        return font->CalcTextSizeA(px * s, FLT_MAX, wrap, text).y;
    }
    ImVec2 Size(float px, const char* text, float wrap = 0.0f) const {
        return font->CalcTextSizeA(px * s, FLT_MAX, wrap, text);
    }
    void Centered(ImVec2 a, ImVec2 b, float px, ImU32 color, const char* text) const {
        const ImVec2 t = Size(px, text);
        draw->AddText(font, px * s, ImVec2((a.x + b.x - t.x) * 0.5f, (a.y + b.y - t.y) * 0.5f), color, text);
    }
    /// A light key cap ("Q", "Esc", an arrow); returns its width.
    float Key(ImVec2 pos, const char* label) const {
        const ImVec2 t = Size(14.0f, label);
        const float w = std::max(t.x + 12.0f * s, 24.0f * s), h = 24.0f * s;
        draw->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), KeyCap, 4.0f * s);
        draw->AddText(font, 14.0f * s, ImVec2(pos.x + (w - t.x) * 0.5f, pos.y + (h - t.y) * 0.5f), Ink, label);
        return w;
    }
    void Arrow(ImVec2 c, bool left, ImU32 color) const {
        const float a = 5.0f * s;
        if (left) draw->AddTriangleFilled(ImVec2(c.x - a, c.y), ImVec2(c.x + a * 0.6f, c.y - a), ImVec2(c.x + a * 0.6f, c.y + a), color);
        else draw->AddTriangleFilled(ImVec2(c.x + a, c.y), ImVec2(c.x - a * 0.6f, c.y - a), ImVec2(c.x - a * 0.6f, c.y + a), color);
    }
};

} // namespace Ui

void Menu() {
    using namespace Ui;
    ImGuiIO& io = ImGui::GetIO();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float s = base_scale;
    if (menu_opened_by_pad.exchange(false)) pad_hints = true;

    // Closing (Insert, Esc, B): ask about pending restart rows first, as Longshot.
    if (close_requested.exchange(false)) {
        if (prompt) {
            prompt = false; // Esc/B on the question: Later
            later = true;
            declined = RestartValues(nullptr);
            SetOpen(false);
            return;
        }
        std::string names;
        const std::vector<int> now = RestartValues(&names);
        if (!names.empty() && !(later && now == declined)) {
            prompt = true;
            prompt_choice = 0;
            prompt_names = names;
        } else {
            SetOpen(false);
            return;
        }
    }

    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##toport_menu", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
    Painter p{ImGui::GetWindowDrawList(), ImGui::GetFont(), s};

    const auto key = [&](ImGuiKey k) {
        if (ImGui::IsKeyPressed(k, true)) {
            pad_hints = false;
            return true;
        }
        return false;
    };
    const auto pad = [&](ImGuiKey k) {
        if (ImGui::IsKeyPressed(k, true)) {
            pad_hints = true;
            return true;
        }
        return false;
    };
    const bool go_up = key(ImGuiKey_UpArrow) | pad(ImGuiKey_GamepadDpadUp) | pad(ImGuiKey_GamepadLStickUp);
    const bool go_down = key(ImGuiKey_DownArrow) | pad(ImGuiKey_GamepadDpadDown) | pad(ImGuiKey_GamepadLStickDown);
    const bool go_left = key(ImGuiKey_LeftArrow) | pad(ImGuiKey_GamepadDpadLeft) | pad(ImGuiKey_GamepadLStickLeft);
    const bool go_right = key(ImGuiKey_RightArrow) | pad(ImGuiKey_GamepadDpadRight) | pad(ImGuiKey_GamepadLStickRight);
    const bool confirm = key(ImGuiKey_Enter) | key(ImGuiKey_KeypadEnter) | key(ImGuiKey_Space) |
                         pad(ImGuiKey_GamepadFaceDown);
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
        pad_hints = true;
        if (armed_action) armed_action = 0; // B cancels an armed Restart/Quit
        else close_requested = true;
    }

    const ImVec2 o = viewport->Pos, size = viewport->Size;
    const ImVec2 e(o.x + size.x, o.y + size.y);
    p.draw->AddRectFilled(o, e, Backdrop);

    // Header: name, tabs between Q and E, version.
    const float header_h = 60.0f * s;
    p.draw->AddRectFilled(o, ImVec2(e.x, o.y + header_h), HeaderBg);
    p.draw->AddLine(ImVec2(o.x, o.y + header_h), ImVec2(e.x, o.y + header_h), Line, 1.0f * s);
    {
        const ImVec2 c(o.x + 34.0f * s, o.y + header_h * 0.5f);
        p.draw->AddCircle(c, 12.0f * s, Accent, 0, 2.0f * s);
        p.draw->AddCircleFilled(c, 4.0f * s, Accent);
        p.Text(ImVec2(o.x + 56.0f * s, o.y + (header_h - p.Size(22.0f, "TOport").y) * 0.5f), 22.0f, Ivory, "TOport");
        const char* version = "v0.2.0 · The Order: 1886";
        const ImVec2 vs = p.Size(13.0f, version);
        p.Text(ImVec2(e.x - 24.0f * s - vs.x, o.y + (header_h - vs.y) * 0.5f), 13.0f, Muted, version);
    }
    if (!prompt && (key(ImGuiKey_Q) | pad(ImGuiKey_GamepadL1))) tab = (tab + 2) % 3, armed_action = 0;
    if (!prompt && (key(ImGuiKey_E) | pad(ImGuiKey_GamepadR1) | key(ImGuiKey_Tab))) tab = (tab + 1) % 3, armed_action = 0;
    {
        float tabs_w = 0.0f;
        for (int t = 0; t < 3; ++t) tabs_w += p.Size(18.0f, TabName(t)).x + 40.0f * s;
        float x = (o.x + e.x - tabs_w) * 0.5f;
        p.Key(ImVec2(x - 40.0f * s, o.y + (header_h - 24.0f * s) * 0.5f), pad_hints ? "LB" : "Q");
        for (int t = 0; t < 3; ++t) {
            const float w = p.Size(18.0f, TabName(t)).x + 40.0f * s;
            const ImVec2 t0(x, o.y + 8.0f * s), t1(x + w, o.y + header_h);
            const bool hovered = !prompt && ImGui::IsMouseHoveringRect(t0, t1);
            if (hovered && ImGui::IsMouseClicked(0)) tab = t, armed_action = 0;
            if (t == tab) {
                p.draw->AddRectFilled(t0, t1, IM_COL32(32, 37, 50, 255), 6.0f * s, ImDrawFlags_RoundCornersTop);
                p.draw->AddRectFilled(ImVec2(t0.x + 10.0f * s, t1.y - 3.0f * s), ImVec2(t1.x - 10.0f * s, t1.y), Accent);
            }
            p.Centered(t0, t1, 18.0f, t == tab ? Ivory : hovered ? Ivory : Muted, TabName(t));
            x += w;
        }
        p.Key(ImVec2(x + 16.0f * s, o.y + (header_h - 24.0f * s) * 0.5f), pad_hints ? "RB" : "E");
    }

    std::vector<Row> rows = TabRows(tab);
    int& sel = selected[tab];
    for (size_t i = 0; i < rows.size(); ++i) {
        if (!selected_label[tab].empty() && rows[i].label == selected_label[tab]) sel = int(i);
    }
    sel = std::clamp(sel, 0, int(rows.size()) - 1);
    if (!prompt) {
        if (go_up) sel = (sel + int(rows.size()) - 1) % int(rows.size()), armed_action = 0;
        if (go_down) sel = (sel + 1) % int(rows.size()), armed_action = 0;
        if (rows[sel].kind != Kind::Action) {
            if (go_left) Activate(rows[sel], -1);
            if (go_right || confirm) Activate(rows[sel], +1);
        } else if (confirm) {
            Activate(rows[sel], +1);
        }
    }

    // Body: rows on the left, the help card on the right.
    const float footer_h = 54.0f * s;
    const float top = o.y + header_h + 22.0f * s, bottom = e.y - footer_h - 8.0f * s;
    const float list_x0 = o.x + std::max(40.0f * s, size.x * 0.05f);
    const float list_x1 = o.x + size.x * 0.555f;
    const float split = list_x0 + (list_x1 - list_x0) * 0.56f; // label | value
    const float row_h = 38.0f * s, gap = 6.0f * s, section_h = 44.0f * s;
    std::vector<float> tops(rows.size());
    float content = 0.0f;
    for (size_t i = 0; i < rows.size(); ++i) {
        if (!rows[i].section.empty()) content += section_h;
        tops[i] = content;
        content += row_h + gap;
    }
    const float view_h = bottom - top;
    float& sc = scroll[tab];
    const bool in_list = !prompt && ImGui::IsMouseHoveringRect(ImVec2(list_x0 - 20.0f * s, top), ImVec2(list_x1, bottom));
    if (in_list && io.MouseWheel != 0.0f) sc -= io.MouseWheel * (row_h + gap) * 2.0f;
    else {
        const float first = tops[sel] - (rows[sel].section.empty() ? 0.0f : section_h);
        if (first < sc) sc = first;
        if (tops[sel] + row_h > sc + view_h) sc = tops[sel] + row_h - view_h;
    }
    sc = std::clamp(sc, 0.0f, std::max(0.0f, content - view_h));
    // The list's rail, as Longshot's: a thin line with the visible part in the accent.
    {
        const float rx = list_x0 - 22.0f * s;
        p.draw->AddRectFilled(ImVec2(rx, top), ImVec2(rx + 2.0f * s, bottom), IM_COL32(30, 34, 46, 255));
        const float h = content > view_h ? view_h * view_h / content : view_h;
        const float t = content > view_h ? (view_h - h) * sc / (content - view_h) : 0.0f;
        p.draw->AddRectFilled(ImVec2(rx, top + t), ImVec2(rx + 3.0f * s, top + t + h), Accent, 1.5f * s);
    }
    p.draw->PushClipRect(ImVec2(list_x0 - 4.0f * s, top), ImVec2(list_x1 + 4.0f * s, bottom), true);
    const bool mouse_moved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
    for (size_t i = 0; i < rows.size(); ++i) {
        Row& row = rows[i];
        const float y = top + tops[i] - sc;
        if (!row.section.empty()) {
            const float hy = y - section_h + 12.0f * s;
            const ImVec2 hs = p.Size(17.0f, row.section.c_str());
            p.Text(ImVec2(list_x0, hy), 17.0f, Accent, row.section.c_str());
            p.draw->AddLine(ImVec2(list_x0 + hs.x + 16.0f * s, hy + hs.y * 0.55f),
                            ImVec2(list_x1, hy + hs.y * 0.55f), Line, 1.0f * s);
        }
        const ImVec2 r0(list_x0, y), r1(list_x1, y + row_h);
        const bool hovered = in_list && ImGui::IsMouseHoveringRect(r0, r1);
        if (hovered && mouse_moved) sel = int(i), pad_hints = false;
        const bool is_sel = int(i) == sel;
        // Label cell.
        p.draw->AddRectFilled(r0, ImVec2(split, r1.y), is_sel ? LabelCellSel : LabelCell, 3.0f * s, ImDrawFlags_RoundCornersLeft);
        if (is_sel) p.draw->AddRectFilled(r0, ImVec2(r0.x + 4.0f * s, r1.y), Accent, 3.0f * s, ImDrawFlags_RoundCornersLeft);
        const ImVec2 ls = p.Size(17.0f, row.label.c_str());
        p.Text(ImVec2(r0.x + 18.0f * s, y + (row_h - ls.y) * 0.5f), 17.0f, Ivory, row.label.c_str());
        if (row.restart && row.current != row.start) {
            const char* tag = L("Após reiniciar", "After restart");
            const ImVec2 ts = p.Size(12.0f, tag);
            const ImVec2 g0(r0.x + 30.0f * s + ls.x, y + (row_h - ts.y - 6.0f * s) * 0.5f);
            p.draw->AddRect(g0, ImVec2(g0.x + ts.x + 12.0f * s, g0.y + ts.y + 6.0f * s), AccentDim, 9.0f * s, 0, 1.0f * s);
            p.Text(ImVec2(g0.x + 6.0f * s, g0.y + 3.0f * s), 12.0f, Accent, tag);
        }
        // Value cell.
        const ImVec2 v0(split, y), v1(list_x1, y + row_h);
        p.draw->AddRectFilled(v0, v1, ValueCell, 3.0f * s, ImDrawFlags_RoundCornersRight);
        p.draw->AddRect(r0, r1, CellBorder, 3.0f * s, 0, 1.0f * s);
        int index = -1;
        for (size_t k = 0; k < row.options.size(); ++k) {
            if (row.options[k].value == row.current) index = int(k);
        }
        const bool click = hovered && ImGui::IsMouseClicked(0);
        const float mx = io.MousePos.x;
        if (row.kind == Kind::Pair) {
            const float mid = (v0.x + v1.x) * 0.5f, pad_y = 3.0f * s;
            for (int k = 0; k < 2; ++k) {
                const ImVec2 h0(k ? mid : v0.x + 3.0f * s, v0.y + pad_y), h1(k ? v1.x - 3.0f * s : mid, v1.y - pad_y);
                const bool on = index == k;
                if (on) p.draw->AddRectFilled(h0, h1, is_sel ? Accent : Segment, 3.0f * s);
                p.Centered(h0, h1, 16.0f, on ? (is_sel ? Ink : Ivory) : Faint, row.options[k].text.c_str());
            }
            if (click && mx >= v0.x) {
                const int want = mx < mid ? 0 : 1;
                if (want != index) Activate(row, +1);
            }
        } else if (row.kind == Kind::Slider) {
            const float t0x = v0.x + 26.0f * s, t1x = v1.x - 26.0f * s;
            const float ty = v1.y - 10.0f * s;
            const float f = row.options.size() > 1 ? float(std::max(index, 0)) / float(row.options.size() - 1) : 0.0f;
            p.draw->AddLine(ImVec2(t0x, ty), ImVec2(t1x, ty), IM_COL32(52, 58, 78, 255), 2.0f * s);
            p.draw->AddLine(ImVec2(t0x, ty), ImVec2(t0x + (t1x - t0x) * f, ty), Accent, 2.0f * s);
            p.draw->AddNgonFilled(ImVec2(t0x + (t1x - t0x) * f, ty), 5.0f * s, Accent, 4);
            p.Centered(ImVec2(v0.x, v0.y), ImVec2(v1.x, ty - 4.0f * s), 15.0f, Ivory,
                       index >= 0 ? row.options[index].text.c_str() : "?");
            p.Arrow(ImVec2(v0.x + 12.0f * s, (v0.y + v1.y) * 0.5f), true, is_sel ? Accent : Muted);
            p.Arrow(ImVec2(v1.x - 12.0f * s, (v0.y + v1.y) * 0.5f), false, is_sel ? Accent : Muted);
            if (click && mx >= v0.x) Activate(row, mx < (v0.x + v1.x) * 0.5f ? -1 : +1);
        } else if (row.kind == Kind::Action) {
            const bool armed = ActionArmed(row.action);
            const char* text = armed ? L("Aperte de novo", "Press again")
                                     : row.action == 1 ? L("Reiniciar", "Restart") : L("Sair", "Quit");
            const ImVec2 b0(v0.x + 3.0f * s, v0.y + 3.0f * s), b1(v1.x - 3.0f * s, v1.y - 3.0f * s);
            if (is_sel || armed) p.draw->AddRectFilled(b0, b1, armed ? Warn : Accent, 3.0f * s);
            p.Centered(b0, b1, 16.0f, is_sel || armed ? Ink : Ivory, text);
            if (click && mx >= v0.x) Activate(row, +1);
        } else {
            const ImVec2 b0(v0.x + 3.0f * s, v0.y + 3.0f * s), b1(v1.x - 3.0f * s, v1.y - 3.0f * s);
            if (is_sel) p.draw->AddRectFilled(b0, b1, Accent, 3.0f * s);
            const ImU32 fg = is_sel ? Ink : Ivory;
            p.draw->PushClipRect(ImVec2(b0.x + 22.0f * s, b0.y), ImVec2(b1.x - 22.0f * s, b1.y), true);
            p.Centered(b0, b1, 16.0f, fg, index >= 0 ? row.options[index].text.c_str() : "?");
            p.draw->PopClipRect();
            p.Arrow(ImVec2(b0.x + 11.0f * s, (b0.y + b1.y) * 0.5f), true, is_sel ? Ink : Muted);
            p.Arrow(ImVec2(b1.x - 11.0f * s, (b0.y + b1.y) * 0.5f), false, is_sel ? Ink : Muted);
            if (click && mx >= v0.x) Activate(row, mx < v0.x + 40.0f * s ? -1 : +1);
        }
    }
    p.draw->PopClipRect();
    selected_label[tab] = rows[sel].label;

    // The help card, vertically centred beside the rows.
    {
        const Row& row = rows[sel];
        const float cx0 = list_x1 + size.x * 0.045f, cx1 = e.x - 24.0f * s;
        const float pad_x = 22.0f * s, inner = cx1 - cx0 - 2.0f * pad_x;
        const float title_h = p.Size(18.0f, row.label.c_str(), inner).y;
        const float desc_h = p.Size(15.0f, row.desc.c_str(), inner).y;
        const std::string note = !row.note.empty() ? row.note
                                 : row.restart ? L("Vale depois de reiniciar o jogo.", "Takes effect after a restart.")
                                 : row.kind == Kind::Action ? std::string()
                                                            : L("Vale na hora.", "Applies immediately.");
        const float note_h = note.empty() ? 0.0f : p.Size(13.0f, note.c_str(), inner - 14.0f * s).y + 14.0f * s;
        const float card_h = std::max(360.0f * s, title_h + desc_h + note_h + 70.0f * s);
        const float cy0 = top + std::max(0.0f, (view_h - card_h) * 0.5f);
        p.draw->AddRectFilled(ImVec2(cx0, cy0), ImVec2(cx1, cy0 + card_h), Card, 6.0f * s);
        p.draw->AddRect(ImVec2(cx0, cy0), ImVec2(cx1, cy0 + card_h), CellBorder, 6.0f * s, 0, 1.0f * s);
        float y = cy0 + 22.0f * s;
        y += p.Text(ImVec2(cx0 + pad_x, y), 18.0f, Ivory, row.label.c_str(), inner) + 10.0f * s;
        y += p.Text(ImVec2(cx0 + pad_x, y), 15.0f, IM_COL32(200, 204, 216, 255), row.desc.c_str(), inner) + 14.0f * s;
        if (!note.empty()) {
            p.draw->AddRectFilled(ImVec2(cx0 + pad_x, y), ImVec2(cx0 + pad_x + 3.0f * s, y + note_h - 10.0f * s),
                                  row.note.empty() ? Accent : Warn);
            p.Text(ImVec2(cx0 + pad_x + 14.0f * s, y), 13.0f, row.note.empty() ? Muted : Warn, note.c_str(), inner - 14.0f * s);
        }
    }

    // Footer: the keys, right-aligned.
    {
        const float fy = e.y - footer_h;
        p.draw->AddLine(ImVec2(o.x, fy), ImVec2(e.x, fy), Line, 1.0f * s);
        const float cy = fy + footer_h * 0.5f;
        float x = e.x - 24.0f * s;
        const auto hint = [&](const char* label, std::initializer_list<const char*> keys) {
            float w = 0.0f;
            for (const char* k : keys) w += std::max(p.Size(14.0f, k).x + 12.0f * s, 24.0f * s) + 4.0f * s;
            x -= w;
            float kx = x;
            for (const char* k : keys) kx += p.Key(ImVec2(kx, cy - 12.0f * s), k) + 4.0f * s;
            const ImVec2 ls = p.Size(15.0f, label);
            x -= ls.x + 8.0f * s;
            p.Text(ImVec2(x, cy - ls.y * 0.5f), 15.0f, Muted, label);
            x -= 26.0f * s;
        };
        if (pad_hints) {
            hint(L("Fechar", "Close"), {"B"});
            hint(L("Abas", "Tabs"), {"LB", "RB"});
            hint(L("Mudar", "Change"), {"◀", "▶"});
            hint(L("Escolher", "Choose"), {"▲", "▼"});
        } else {
            hint(L("Fechar", "Close"), {"Esc"});
            hint(L("Abas", "Tabs"), {"Q", "E"});
            hint(L("Mudar", "Change"), {"◀", "▶"});
            hint(L("Escolher", "Choose"), {"▲", "▼"});
        }
    }

    // The restart question.
    if (prompt) {
        if (go_left || go_right) prompt_choice ^= 1;
        p.draw->AddRectFilled(o, e, IM_COL32(0, 0, 0, 150));
        const float w = std::min(620.0f * s, size.x - 80.0f * s);
        const std::string text = std::string(L("Vale depois de reiniciar: ", "Takes effect after a restart: ")) + prompt_names + ".";
        const float text_h = p.Size(15.0f, text.c_str(), w - 48.0f * s).y;
        const float h = text_h + 150.0f * s;
        const ImVec2 a((o.x + e.x - w) * 0.5f, (o.y + e.y - h) * 0.5f), b(a.x + w, a.y + h);
        p.draw->AddRectFilled(a, b, Card, 8.0f * s);
        p.draw->AddRect(a, b, AccentDim, 8.0f * s, 0, 1.2f * s);
        p.Text(ImVec2(a.x + 24.0f * s, a.y + 20.0f * s), 19.0f, Ivory, L("Requer reinício", "Restart needed"));
        p.Text(ImVec2(a.x + 24.0f * s, a.y + 56.0f * s), 15.0f, IM_COL32(200, 204, 216, 255), text.c_str(), w - 48.0f * s);
        const char* labels[2] = {L("Depois", "Later"), L("Reiniciar agora", "Restart now")};
        const float bw = (w - 72.0f * s) * 0.5f, by = b.y - 58.0f * s;
        bool prompt_click = false;
        for (int k = 0; k < 2; ++k) {
            const ImVec2 b0(a.x + 24.0f * s + k * (bw + 24.0f * s), by), b1(b0.x + bw, by + 38.0f * s);
            const bool hovered = ImGui::IsMouseHoveringRect(b0, b1);
            if (hovered && mouse_moved) prompt_choice = k;
            const bool on = prompt_choice == k;
            p.draw->AddRectFilled(b0, b1, on ? Accent : Segment, 4.0f * s);
            p.Centered(b0, b1, 16.0f, on ? Ink : Ivory, labels[k]);
            if (hovered && ImGui::IsMouseClicked(0)) prompt_choice = k, prompt_click = true;
        }
        if (confirm || prompt_click) {
            prompt = false;
            if (prompt_choice == 1) {
                ImGui::End();
                EndSession(75);
                return;
            }
            later = true;
            declined = RestartValues(nullptr);
            ImGui::End();
            SetOpen(false);
            return;
        }
    }
    ImGui::End();
}

// The game's text dialog: what is typed, and how to finish (keyboard or controller).
void TextEntryBox() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.42f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(viewport->WorkSize.x * 0.32f, 0.0f),
                                        ImVec2(viewport->WorkSize.x * 0.8f, FLT_MAX));
    ImGui::SetNextWindowBgAlpha(0.92f);
    ImGui::Begin("##text_entry", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextColored(ImVec4(0.85f, 0.72f, 0.45f, 1.0f), "%s", text_entry_prompt.c_str());
    ImGui::Separator();
    ImGui::SetWindowFontScale(1.4f);
    ImGui::Text("%s_", text_entry_text.c_str());
    ImGui::SetWindowFontScale(1.0f);
    ImGui::Separator();
    ImGui::TextDisabled("Keyboard: type, Backspace to erase, Enter = OK, Esc = cancel");
    ImGui::TextDisabled("Controller: Cross (A) = OK, Circle (B) = cancel");
    ImGui::End();
}

/// What the frame was made with, for the counters: the startup AA mode or the output upscaler.
std::string ImageMode() {
    const auto& s = BbSettings::Get();
    if (s.startup_order_output != 1080) {
        const int u = s.startup_order_upscaler;
        const char* name = u == BbSettings::UpscalerFsr3   ? "FSR 3.1"
                           : u == BbSettings::UpscalerFsr4 ? "FSR 4"
                           : u == BbSettings::UpscalerDlss ? "DLSS"
                                                           : L("ampliação simples", "simple scaling");
        return std::string(name) + " " + std::to_string(s.startup_order_output) + "p";
    }
    return Ui::AaName(s.startup_order_aa);
}

void FpsCounter() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float s = base_scale;
    const float pad = 12.0f * s;
    const auto& settings = BbSettings::Get();
    const float fps = frame_ms_avg > 0.0f ? 1000.0f / frame_ms_avg : 0.0f;
    const unsigned limit = settings.frame_limit.load();
    if (!settings.overlay_detail.load()) {
        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - pad,
                                       viewport->WorkPos.y + pad),
                                ImGuiCond_Always, ImVec2(1.0f, 0.0f));
        ImGui::SetNextWindowBgAlpha(0.5f);
        ImGui::Begin("##fps", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                         ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                         ImGuiWindowFlags_NoFocusOnAppearing);
        if (limit) {
            ImGui::Text("%.0f FPS  %.1f ms  %s %u", fps, frame_ms_avg, L("limite", "limit"), limit);
        } else {
            ImGui::Text("%.0f FPS  %.1f ms", fps, frame_ms_avg);
        }
        ImGui::End();
        return;
    }
    // Full overlay: frame rate, a frame-time graph, the GPU and the image mode.
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    const float w = 330.0f * s, graph_h = 54.0f * s;
    const ImVec2 a(viewport->WorkPos.x + viewport->WorkSize.x - pad - w, viewport->WorkPos.y + pad);
    const float h = 196.0f * s;
    const ImVec2 b(a.x + w, a.y + h);
    draw->AddRectFilled(a, b, IM_COL32(12, 13, 14, 205), 10.0f * s);
    draw->AddRect(a, b, IM_COL32(60, 62, 63, 200), 10.0f * s, 0, 1.0f * s);
    const ImU32 fps_color = !limit || fps >= float(limit) * 0.9f ? IM_COL32(126, 214, 140, 255)
                            : fps >= float(limit) * 0.6f        ? IM_COL32(230, 196, 110, 255)
                                                                : IM_COL32(236, 120, 96, 255);
    char text[96];
    std::snprintf(text, sizeof(text), "%.0f", fps);
    const ImVec2 big = font->CalcTextSizeA(40.0f * s, FLT_MAX, 0.0f, text);
    draw->AddText(font, 40.0f * s, ImVec2(a.x + 18.0f * s, a.y + 10.0f * s), fps_color, text);
    draw->AddText(font, 17.0f * s, ImVec2(a.x + 24.0f * s + big.x, a.y + 30.0f * s),
                  IM_COL32(170, 165, 156, 255), "FPS");
    std::snprintf(text, sizeof(text), "%.1f ms", frame_ms_avg);
    const ImVec2 ms = font->CalcTextSizeA(17.0f * s, FLT_MAX, 0.0f, text);
    draw->AddText(font, 17.0f * s, ImVec2(b.x - 18.0f * s - ms.x, a.y + 16.0f * s),
                  IM_COL32(200, 196, 188, 255), text);
    if (limit) {
        std::snprintf(text, sizeof(text), "%s %u", L("limite", "limit"), limit);
        const ImVec2 ls = font->CalcTextSizeA(14.0f * s, FLT_MAX, 0.0f, text);
        draw->AddText(font, 14.0f * s, ImVec2(b.x - 18.0f * s - ls.x, a.y + 38.0f * s),
                      IM_COL32(130, 126, 120, 255), text);
    }
    // Frame times, oldest to newest; the scale holds 33 ms or the worst spike.
    const ImVec2 g0(a.x + 16.0f * s, a.y + 66.0f * s), g1(b.x - 16.0f * s, g0.y + graph_h);
    draw->AddRectFilled(g0, g1, IM_COL32(24, 26, 27, 220), 4.0f * s);
    float top = 33.4f;
    for (float v : frame_ms_ring) top = std::max(top, v);
    if (limit) {
        const float target = 1000.0f / float(limit);
        const float ty = g1.y - (g1.y - g0.y) * std::min(target / top, 1.0f);
        draw->AddLine(ImVec2(g0.x, ty), ImVec2(g1.x, ty), IM_COL32(126, 214, 140, 70), 1.0f * s);
    }
    ImVec2 points[GraphSize];
    for (int i = 0; i < GraphSize; ++i) {
        const float v = frame_ms_ring[(frame_ms_next + i) % GraphSize];
        points[i] = ImVec2(g0.x + (g1.x - g0.x) * float(i) / float(GraphSize - 1),
                           g1.y - (g1.y - g0.y - 2.0f * s) * std::min(v / top, 1.0f));
    }
    draw->AddPolyline(points, GraphSize, IM_COL32(110, 190, 235, 255), 0, 1.5f * s);
    float y = g1.y + 12.0f * s;
    const auto line = [&](const char* label, const std::string& value, ImU32 color) {
        draw->AddText(font, 15.0f * s, ImVec2(a.x + 18.0f * s, y), IM_COL32(130, 126, 120, 255), label);
        draw->PushClipRect(ImVec2(a.x + 90.0f * s, y), ImVec2(b.x - 14.0f * s, y + 22.0f * s), true);
        draw->AddText(font, 15.0f * s, ImVec2(a.x + 90.0f * s, y), color, value.c_str());
        draw->PopClipRect();
        y += 24.0f * s;
    };
    line("GPU", gpu_name, IM_COL32(230, 226, 218, 255));
    line(L("Imagem", "Image"), ImageMode(), IM_COL32(128, 198, 242, 255));
}

} // namespace

void Init(const Vulkan::Instance& instance, vk::Format format, u32 image_count) {
    std::scoped_lock lock{imgui_mutex};
    if (initialized) {
        return;
    }
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // window positions are not kept
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.BackendPlatformName = "bbport";

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.Colors[ImGuiCol_WindowBg].w = 0.92f;

    ImFontConfig font_config;
    font_config.FontDataOwnedByAtlas = false;
    io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(bb_font_ttf),
                                   int(bb_font_ttf_end - bb_font_ttf), 18.0f, &font_config);

    gpu_name = instance.GetPhysicalDevice().getProperties().deviceName.data();
    if (const auto paren = gpu_name.find(" ("); paren != std::string::npos) {
        gpu_name.erase(paren); // "AMD Radeon RX 7900 XTX (RADV NAVI31)": the driver's tag
    }

    const vk::Instance vk_instance = instance.GetInstance();
    ImGui_ImplVulkan_LoadFunctions(
        instance.ApiVersion(),
        [](const char* name, void* user) {
            return VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr(
                *static_cast<const vk::Instance*>(user), name);
        },
        const_cast<vk::Instance*>(&vk_instance));

    const VkFormat color_format = static_cast<VkFormat>(format);
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = instance.ApiVersion();
    info.Instance = vk_instance;
    info.PhysicalDevice = instance.GetPhysicalDevice();
    info.Device = instance.GetDevice();
    info.QueueFamily = instance.GetGraphicsQueueFamilyIndex();
    info.Queue = instance.GetGraphicsQueue();
    info.DescriptorPoolSize = 16;
    info.MinImageCount = std::max(image_count, 2u);
    info.ImageCount = std::max(image_count, 2u);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &color_format,
    };
    if (!ImGui_ImplVulkan_Init(&info)) {
        std::printf("Overlay: ImGui Vulkan backend init failed\n");
        ImGui::DestroyContext();
        return;
    }
    initialized = true;
    std::printf("Overlay: menu ready (Insert, or Select + Start on a controller)\n");
}

void UpdateTextInput(SDL_Window* window) {
    bool want = false;
    {
        std::scoped_lock lock{imgui_mutex};
        want = initialized && menu_open && ImGui::GetIO().WantTextInput;
    }
    if (want != SDL_TextInputActive(window)) {
        if (want) {
            SDL_StartTextInput(window);
        } else {
            SDL_StopTextInput(window);
        }
    }
}

bool HandleEvent(const SDL_Event& event) {
    std::scoped_lock lock{imgui_mutex};
    if (!initialized) {
        return false;
    }
    ImGuiIO& io = ImGui::GetIO();
    const bool is_open = menu_open;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        const bool down = event.type == SDL_EVENT_KEY_DOWN;
        if (down && !event.key.repeat &&
            (event.key.key == SDLK_INSERT || (is_open && event.key.key == SDLK_ESCAPE))) {
            if (is_open) {
                close_requested = true;
            } else {
                SetOpen(true);
            }
            return true;
        }
        if (!is_open) {
            return false;
        }
        io.AddKeyEvent(ImGuiMod_Ctrl, (event.key.mod & SDL_KMOD_CTRL) != 0);
        io.AddKeyEvent(ImGuiMod_Shift, (event.key.mod & SDL_KMOD_SHIFT) != 0);
        io.AddKeyEvent(ImGuiMod_Alt, (event.key.mod & SDL_KMOD_ALT) != 0);
        if (const ImGuiKey key = KeyFromSdl(event.key.key); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        const bool down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        const u8 button = event.gbutton.button;
        // TOport: The Order uses L3+R3 in play and the touchpad / Select button for its photo
        // mode, so every controller button stays the game's; the menu opens with Insert or
        // with Select + Start pressed together (Render opens it on the next frame).
        if (button == SDL_GAMEPAD_BUTTON_BACK || button == SDL_GAMEPAD_BUTTON_START) {
            (button == SDL_GAMEPAD_BUTTON_BACK ? pad_back : pad_start).store(down);
            if (pad_back && pad_start) {
                if (!pad_combo_since && !pad_combo_used) pad_combo_since = NowNs();
            } else {
                pad_combo_since = 0;
                if (!pad_back && !pad_start) pad_combo_used = false;
            }
        }
        if (!is_open) {
            return false;
        }
        if (const ImGuiKey key = KeyFromGamepad(button); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        // TOport menu: the left stick moves like the D-pad.
        if (!is_open) {
            return false;
        }
        const float v = float(event.gaxis.value) / 32767.0f;
        const auto analog = [&](ImGuiKey negative, ImGuiKey positive) {
            io.AddKeyAnalogEvent(negative, v < -0.5f, v < 0.0f ? -v : 0.0f);
            io.AddKeyAnalogEvent(positive, v > 0.5f, v > 0.0f ? v : 0.0f);
        };
        if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) {
            analog(ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight);
        } else if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
            analog(ImGuiKey_GamepadLStickUp, ImGuiKey_GamepadLStickDown);
        }
        return true;
    }
    case SDL_EVENT_TEXT_INPUT: {
        // Typed characters (Ctrl+click on a slider, a text field): key events alone erase but
        // do not type. SDL sends them while text input is on (UpdateTextInput).
        if (!is_open) {
            return false;
        }
        io.AddInputCharactersUTF8(event.text.text);
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        if (!is_open) {
            return false;
        }
        const float density = PixelDensity(event.motion.windowID);
        io.AddMousePosEvent(event.motion.x * density, event.motion.y * density);
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (!is_open) {
            return false;
        }
        const int button = event.button.button == SDL_BUTTON_LEFT    ? 0
                           : event.button.button == SDL_BUTTON_RIGHT  ? 1
                           : event.button.button == SDL_BUTTON_MIDDLE ? 2
                                                                      : -1;
        if (button >= 0) {
            io.AddMouseButtonEvent(button, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        }
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (!is_open) {
            return false;
        }
        io.AddMouseWheelEvent(event.wheel.x, event.wheel.y);
        return true;
    default:
        return false;
    }
}

bool Visible() {
    return initialized && (menu_open || text_entry_active || BbSettings::Get().show_fps);
}

int ExitCode() {
    return exit_code.load();
}

bool CapturesInput() {
    return menu_open || text_entry_active;
}

void SetTextEntry(bool active, const std::string& prompt, const std::string& text) {
    std::scoped_lock lock{imgui_mutex};
    text_entry_active = active;
    text_entry_prompt = prompt;
    text_entry_text = text;
}

/// TOport: loading_1.bmp .. loading_3.bmp next to bb-probe.exe (24/32-bit BMP, any size), shown
/// as a carousel behind the preload screen. None: the plain screen.
std::vector<ImTextureData*> LoadingImages() {
    static std::vector<ImTextureData*> images;
    static bool loaded = false;
    if (loaded) {
        return images;
    }
    loaded = true;
    const char* base = SDL_GetBasePath();
    for (int i = 1; i <= 3; ++i) {
        const std::string path = std::string(base ? base : "") + "loading_" + std::to_string(i) + ".bmp";
        SDL_Surface* bmp = SDL_LoadBMP(path.c_str());
        if (!bmp) {
            continue;
        }
        SDL_Surface* rgba = SDL_ConvertSurface(bmp, SDL_PIXELFORMAT_RGBA32);
        SDL_DestroySurface(bmp);
        if (!rgba) {
            continue;
        }
        auto* tex = IM_NEW(ImTextureData)();
        tex->Create(ImTextureFormat_RGBA32, rgba->w, rgba->h);
        tex->UseColors = true;
        for (int y = 0; y < rgba->h; ++y) {
            std::memcpy(static_cast<u8*>(tex->GetPixels()) + size_t(y) * rgba->w * 4,
                        static_cast<const u8*>(rgba->pixels) + size_t(y) * rgba->pitch,
                        size_t(rgba->w) * 4);
        }
        SDL_DestroySurface(rgba);
        ImGui::RegisterUserTexture(tex);
        images.push_back(tex);
    }
    std::printf("Loading screen: %zu image(s)\n", images.size());
    return images;
}

void RenderLoading(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D extent, u32 built,
                   u32 total, double seconds) {
    if (!initialized) {
        return;
    }
    std::scoped_lock lock{imgui_mutex};
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(extent.width), float(extent.height));
    io.DeltaTime = 1.0f / 30.0f;
    const float scale = std::max(float(extent.height) / 1080.0f, 0.75f);
    if (std::abs(scale - base_scale) > 0.01f) {
        ImGuiStyle& style = ImGui::GetStyle();
        style.ScaleAllSizes(scale / base_scale);
        style.FontScaleMain = scale;
        base_scale = scale;
    }

    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    const ImVec2 size = io.DisplaySize;
    const ImU32 gold = IM_COL32(201, 162, 92, 255);
    const ImU32 dim = IM_COL32(150, 140, 125, 255);
    // Dark vignette: a warm center fading to black at the edges.
    draw->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(size.x, size.y * 0.5f),
                                  IM_COL32(6, 5, 4, 255), IM_COL32(6, 5, 4, 255),
                                  IM_COL32(24, 19, 14, 255), IM_COL32(24, 19, 14, 255));
    draw->AddRectFilledMultiColor(ImVec2(0, size.y * 0.5f), size, IM_COL32(24, 19, 14, 255),
                                  IM_COL32(24, 19, 14, 255), IM_COL32(6, 5, 4, 255),
                                  IM_COL32(6, 5, 4, 255));

    ImFont* font = ImGui::GetFont();
    const auto centered = [&](const char* text, float y, float px, ImU32 color) {
        const ImVec2 ts = font->CalcTextSizeA(px, FLT_MAX, 0.0f, text);
        draw->AddText(font, px, ImVec2((size.x - ts.x) * 0.5f, y), color, text);
        return ts.y;
    };
    // Images: cover the screen (cropped, never stretched); one every 5 s with a 1 s fade.
    const auto images = LoadingImages();
    const auto cover = [&](ImTextureData* tex, int alpha) {
        const float sa = size.x / size.y, ia = float(tex->Width) / float(tex->Height);
        ImVec2 uv0(0, 0), uv1(1, 1);
        if (ia > sa) {
            const float w = sa / ia;
            uv0.x = (1.0f - w) * 0.5f, uv1.x = uv0.x + w;
        } else {
            const float h = ia / sa;
            uv0.y = (1.0f - h) * 0.5f, uv1.y = uv0.y + h;
        }
        draw->AddImage(tex->GetTexRef(), ImVec2(0, 0), size, uv0, uv1, IM_COL32(255, 255, 255, alpha));
    };
    float cy = size.y * 0.42f;
    if (!images.empty()) {
        const double period = 5.0;
        const size_t n = images.size();
        const size_t cur = size_t(seconds / period) % n;
        const float into = float(std::fmod(seconds, period));
        cover(images[cur], 255);
        if (n > 1 && into > period - 1.0) {
            cover(images[(cur + 1) % n], int(255 * (into - (period - 1.0))));
        }
        // Dark band at the bottom so the bar and text stay readable.
        draw->AddRectFilledMultiColor(ImVec2(0, size.y * 0.72f), size, IM_COL32(0, 0, 0, 0),
                                      IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 220),
                                      IM_COL32(0, 0, 0, 220));
        cy = size.y - 190.0f * scale;
    } else {
        centered("THE ORDER: 1886", cy - 70.0f * scale, 56.0f * scale, gold);
        const float line_w = 260.0f * scale;
        draw->AddLine(ImVec2((size.x - line_w) * 0.5f, cy + 4.0f * scale),
                      ImVec2((size.x + line_w) * 0.5f, cy + 4.0f * scale),
                      IM_COL32(201, 162, 92, 140), 1.5f * scale);
    }
    centered(L("Preparando os shaders", "Preparing the shaders"), cy + 22.0f * scale,
             22.0f * scale, IM_COL32(225, 215, 195, 255));

    // Progress bar: thin gold line; with no known total a segment sweeps across.
    const float bar_w = std::min(560.0f * scale, size.x * 0.6f);
    const float bar_h = 4.0f * scale;
    const ImVec2 b0((size.x - bar_w) * 0.5f, cy + 80.0f * scale);
    const ImVec2 b1(b0.x + bar_w, b0.y + bar_h);
    draw->AddRectFilled(b0, b1, IM_COL32(60, 50, 38, 255), bar_h);
    if (total) {
        const float f = std::clamp(float(built) / float(total), 0.0f, 1.0f);
        draw->AddRectFilled(b0, ImVec2(b0.x + bar_w * f, b1.y), gold, bar_h);
    } else {
        const float t = float(std::fmod(seconds * 0.6, 1.0));
        const float x0 = b0.x + bar_w * std::max(0.0f, t * 1.25f - 0.25f);
        const float x1 = b0.x + bar_w * std::min(1.0f, t * 1.25f);
        draw->AddRectFilled(ImVec2(x0, b0.y), ImVec2(x1, b1.y), gold, bar_h);
    }

    char info[128];
    if (total) {
        std::snprintf(info, sizeof(info), L("%u de %u  ·  %.0f s", "%u of %u  ·  %.0f s"),
                      std::min(built, total), total, seconds);
    } else {
        std::snprintf(info, sizeof(info), L("%u prontos  ·  %.0f s", "%u ready  ·  %.0f s"),
                      built, seconds);
    }
    centered(info, b1.y + 14.0f * scale, 17.0f * scale, dim);
    centered(L("Só nas primeiras aberturas depois de atualizar demora mais.",
               "Only the first starts after an update take longer."),
             size.y - 34.0f * scale, 15.0f * scale, IM_COL32(110, 102, 92, 255));
    ImGui::Render();

    const vk::RenderingAttachmentInfo attachment{
        .imageView = view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    cmdbuf.beginRendering(vk::RenderingInfo{
        .renderArea = {{0, 0}, extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    });
    {
        std::scoped_lock submit_lock{Vulkan::Scheduler::submit_mutex};
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmdbuf);
    }
    cmdbuf.endRendering();
}

void Render(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D extent) {
    // Present interval for the FPS readout (measured also while nothing is drawn).
    const auto now = std::chrono::steady_clock::now();
    const float ms = std::chrono::duration<float, std::milli>(now - last_present).count();
    last_present = now;
    if (ms > 0.0f && ms < 1000.0f) {
        frame_ms_avg = frame_ms_avg == 0.0f ? ms : frame_ms_avg * 0.95f + ms * 0.05f;
        frame_ms_ring[frame_ms_next] = ms;
        frame_ms_next = (frame_ms_next + 1) % GraphSize;
    }
    // Select + Start pressed together opens the menu (HandleEvent tracks the buttons).
    if (const long long since = pad_combo_since.load();
        initialized && since && !menu_open) {
        pad_combo_since = 0;
        pad_combo_used = true;
        menu_opened_by_pad = true;
        std::printf("Overlay: Select + Start on the controller\n");
        std::scoped_lock lock{imgui_mutex};
        SetOpen(true);
    }
    if (!Visible()) {
        return;
    }
    std::scoped_lock lock{imgui_mutex};
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(extent.width), float(extent.height));
    io.DeltaTime = ms > 0.0f && ms < 1000.0f ? ms / 1000.0f : 1.0f / 60.0f;
    // UI scale follows the display height (1080p = 1).
    const float scale = std::max(float(extent.height) / 1080.0f, 0.75f);
    if (std::abs(scale - base_scale) > 0.01f) {
        ImGuiStyle& style = ImGui::GetStyle();
        style.ScaleAllSizes(scale / base_scale);
        style.FontScaleMain = scale;
        base_scale = scale;
    }

    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    if (menu_open) {
        Menu();
    }
    if (BbSettings::Get().show_fps && !menu_open) {
        FpsCounter();
    }
    if (text_entry_active) {
        TextEntryBox();
    }
    ImGui::Render();

    const vk::RenderingAttachmentInfo attachment{
        .imageView = view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    cmdbuf.beginRendering(vk::RenderingInfo{
        .renderArea = {{0, 0}, extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    });
    {
        // Font atlas uploads submit to the graphics queue themselves.
        std::scoped_lock submit_lock{Vulkan::Scheduler::submit_mutex};
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmdbuf);
    }
    cmdbuf.endRendering();
}

} // namespace BbOverlay
