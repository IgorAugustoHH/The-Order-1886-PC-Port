// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_settings.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

namespace BbSettings {

namespace {

const char* Path() {
    const char* env = std::getenv("BB_CONFIG");
    return env && env[0] ? env : "bbport.ini";
}

bool screen_res_read = false; ///< bbport.ini had screen_res (else it follows order_output)

float Clamp(float v, float lo, float hi) {
    return std::clamp(v, lo, hi);
}

void Set(Values& v, const std::string& key, const std::string& value) {
    const float f = float(std::atof(value.c_str()));
    const int i = std::atoi(value.c_str());
    if (key == "upscaler") {
        for (int u = 0; u < UpscalerCount; ++u) {
            if (value == UpscalerName(u)) {
                v.upscaler = u;
            }
        }
    } else if (key == "preset") {
        v.preset = std::clamp(i, 0, PresetCount - 1);
    } else if (key == "sharpen") {
        v.sharpen = i != 0;
    } else if (key == "sharpness") {
        v.sharpness = Clamp(f, 0.0f, 2.0f);
    } else if (key == "jitter") {
        v.jitter = i != 0;
    } else if (key == "reactive") {
        v.reactive = i != 0;
    } else if (key == "object_motion") {
        v.object_motion = i != 0;
    } else if (key == "reactive_scale") {
        v.reactive_scale = Clamp(f, 0.0f, 16.0f);
    } else if (key == "reactive_threshold") {
        v.reactive_threshold = Clamp(f, 0.0f, 1.0f);
    } else if (key == "reactive_max") {
        v.reactive_max = Clamp(f, 0.0f, 1.0f);
    } else if (key == "debug_view") {
        v.debug_view = std::clamp(i, 0, DebugViewCount - 1);
    } else if (key == "show_fps") {
        v.show_fps = i != 0;
    } else if (key == "overlay_detail") {
        v.overlay_detail = i != 0;
    } else if (key == "display_mode") {
        v.display_mode = i == 0 ? 0 : 1; // TOport 0.2.0: no exclusive mode (2 -> borderless)
    } else if (key == "screen_res") {
        for (int r = 0; r < ScreenCount; ++r) {
            if (value == std::to_string(ScreenWidths[r]) + "x" + std::to_string(ScreenHeights[r])) {
                v.screen_res = r;
                screen_res_read = true;
            }
        }
    } else if (key == "spatial_fsr1") {
        v.spatial_fsr1 = i != 0;
    } else if (key == "fsr4_auto_exposure") {
        v.fsr4_auto_exposure = i != 0;
    } else if (key == "fsr4_invert_jitter") {
        v.fsr4_invert_jitter = i != 0;
    } else if (key == "model_lod") {
        v.model_lod = std::clamp(i, -2, 2);
    } else if (key == "live_resolution") {
        v.live_resolution = value == "auto" ? -1 : std::clamp(i, 0, 1);
    } else if (key == "order_aa") {
        for (int m = 0; m < OrderAaCount; ++m) {
            if (value == OrderAaName(m)) {
                v.order_aa = m;
            }
        }
    } else if (key == "order_output") {
        v.order_output = i == 2160 ? 2160 : i == 1440 ? 1440 : 1080;
    } else if (key == "order_upscaler") {
        v.order_upscaler = value == "fsr3"     ? UpscalerFsr3
                           : value == "fsr4"   ? UpscalerFsr4
                           : value == "fsr411" ? UpscalerFsr411
                           : value == "off"    ? UpscalerOff
                                               : UpscalerDlss;
    } else if (key == "order_aspect") {
        v.order_ultrawide = value == "ultrawide";
    } else if (key == "order_resolution") {
        v.order_resolution = value == "retail" ? 800 : i == 720 ? 720 : 1080;
    } else if (key == "game_language") {
        for (const auto& language : GameLanguages) {
            if (language.code == i) {
                v.game_language = i;
            }
        }
    } else if (key == "motion_blur") {
        v.order_motion_blur = i != 0;
    } else if (key == "dof") {
        v.order_dof = i != 0;
    } else if (key == "photo_camera") {
        v.photo_camera = i != 0;
    } else if (key == "fast_loading") {
        v.fast_loading = i != 0;
    } else if (key == "preload_shaders") {
        v.preload_shaders = i != 0;
    } else if (key == "ui_language") {
        v.ui_english = value == "en";
    } else if (key == "fps_limit") {
        v.fps_limit = i <= 30 ? 30u : i <= 60 ? 60u : i <= 90 ? 90u : 120u;
    } else if (key == "output_res") {
        for (int r = 0; r < OutputCount; ++r) {
            if (value == std::to_string(OutputWidths[r]) + "x" + std::to_string(OutputHeights[r])) {
                v.output_res = r;
            }
        }
    } else {
        for (int e = 0; e < EffectCount; ++e) {
            if (key == Effects[e].key) {
                v.effects[e] = i != 0;
            }
        }
    }
}

} // namespace

Values& Get() {
    static Values values;
    return values;
}

void Load() {
    auto& v = Get();
    for (int e = 0; e < EffectCount; ++e) {
        v.effects[e] = Effects[e].default_on;
    }
    if (FILE* file = std::fopen(Path(), "r")) {
        char line[256];
        while (std::fgets(line, sizeof(line), file)) {
            std::string text{line};
            text.erase(text.find_last_not_of(" \t\r\n") + 1);
            const auto eq = text.find('=');
            if (text.empty() || text[0] == '#' || eq == std::string::npos) {
                continue;
            }
            Set(v, text.substr(0, eq), text.substr(eq + 1));
        }
        std::fclose(file);
        std::printf("Settings: %s\n", Path());
    }
    // Environment overrides (scripts, A/B tests).
    if (const char* env = std::getenv("BB_UPSCALER")) {
        v.upscaler = UpscalerOff;
        for (int u = 0; u < UpscalerCount; ++u) {
            if (std::strcmp(env, UpscalerName(u)) == 0) v.upscaler = u;
        }
    }
    const std::pair<const char*, const char*> env_keys[] = {
        {"BB_FSR_SHARPNESS", "sharpness"},        {"BB_JITTER", "jitter"},
        {"BB_REACTIVE", "reactive"},              {"BB_REACTIVE_SCALE", "reactive_scale"},
        {"BB_REACTIVE_THRESHOLD", "reactive_threshold"}, {"BB_REACTIVE_MAX", "reactive_max"},
        {"BB_UPSCALE_PRESET", "preset"},            {"BB_OBJECT_MOTION", "object_motion"},
    };
    for (const auto& [env, key] : env_keys) {
        if (const char* value = std::getenv(env)) {
            Set(v, key, value);
        }
    }
    // TOport 0.2.0: screen_res is only the window's size; the upscale is order_output (its own
    // row, on top of the game image). An older bbport.ini without it: a 1920x1080 window.
    if (!screen_res_read) {
        v.screen_res = 1;
    }
    // The window is created with BB_FULLSCREEN (run.py takes it from display_mode).
    if (const char* env = std::getenv("BB_FULLSCREEN"); env && env[0]) {
        Set(v, "display_mode", env);
    }
    v.startup_preset = v.preset;
    v.startup_upscaler = v.upscaler;
    v.startup_object_motion = v.object_motion;
    for (int e = 0; e < EffectCount; ++e) {
        v.startup_effects[e] = v.effects[e];
    }
    v.startup_model_lod = v.model_lod;
    v.startup_output_res = v.output_res;
    v.startup_live_resolution = v.live_resolution;
    v.startup_order_aa = v.order_aa;
    v.startup_order_resolution = v.order_resolution;
    v.startup_order_output = v.order_output;
    v.startup_order_upscaler = v.order_upscaler;
    v.startup_game_language = v.game_language;
    v.startup_photo_camera = v.photo_camera;
    v.startup_fast_loading = v.fast_loading;
    v.startup_preload_shaders = v.preload_shaders;
    v.startup_order_ultrawide = v.order_ultrawide;
}

bool OrderNeedsRestart() {
    const auto& v = Get();
    // TOport 0.2.0: the window (display_mode, screen_res) applies at once; the upscale and its
    // upscaler (as Longshot's output resolution) take a restart.
    return v.order_aa != v.startup_order_aa || v.order_resolution != v.startup_order_resolution ||
           v.order_output != v.startup_order_output ||
           (v.order_output != 1080 && v.order_upscaler != v.startup_order_upscaler) ||
           v.game_language != v.startup_game_language ||
           v.photo_camera != v.startup_photo_camera || v.fast_loading != v.startup_fast_loading ||
           v.preload_shaders != v.startup_preload_shaders ||
           v.order_ultrawide != v.startup_order_ultrawide;
}

const char* OrderAaName(int mode) {
    static constexpr const char* names[OrderAaCount] = {
        "game",          "dlaa",          "quality",          "balanced",
        "performance",   "ultra",         "fsr4",             "fsr4_quality",
        "fsr4_balanced", "fsr4_performance", "fsr4_ultra"};
    return names[std::clamp(mode, 0, OrderAaCount - 1)];
}

void ConfigureUpscalerSupport(bool fsr4, bool fsr411) {
    auto& v = Get();
    v.fsr4_supported = fsr4;
    v.fsr411_supported = fsr4 && fsr411;
    const int requested = v.upscaler;
    if ((requested == UpscalerFsr4 && !v.fsr4_supported) ||
        (requested == UpscalerFsr411 && !v.fsr411_supported)) {
        v.fsr4_problem = "GPU does not support the selected FSR 4 shaders; using FSR 3.1";
        std::printf("Upscaler: %s unsupported on this GPU; falling back to FSR 3.1 before the first frame\n",
                    UpscalerName(requested));
        v.upscaler = UpscalerFsr3;
    }
}

void ConfigureDlssSupport(bool available, const char* problem) {
    auto& v = Get();
    v.dlss_supported = available;
    static std::string kept;
    kept = problem ? problem : "";
    v.dlss_problem = available || kept.empty() ? nullptr : kept.c_str();
    if (v.upscaler == UpscalerDlss && !available) {
        std::printf("Upscaler: DLSS unavailable (%s); falling back to FSR 3.1\n",
                    kept.empty() ? "bbport_dlss.dll or nvngx_dlss.dll missing" : kept.c_str());
        v.upscaler = UpscalerFsr3;
    }
}

bool FixedRenderSession() {
    const char* size = std::getenv("BB_RENDER_RES");
    return size && size[0];
}

int RenderPreset() {
    const auto& v = Get();
    return FixedRenderSession() ? v.startup_preset :
        v.upscaler == UpscalerTaa ? NativeAA : v.preset.load();
}

bool ResolutionNeedsRestart() {
    const auto& v = Get();
    // TAA needs the live path (native guest targets): run.sh selects it on restart.
    return FixedRenderSession() &&
        (v.preset != v.startup_preset || v.output_res != v.startup_output_res ||
         (v.upscaler == UpscalerOff) != (v.startup_upscaler == UpscalerOff) ||
         (v.upscaler == UpscalerTaa) != (v.startup_upscaler == UpscalerTaa));
}

void Save() {
    const auto& v = Get();
    FILE* file = std::fopen(Path(), "w");
    if (!file) {
        std::printf("Settings: cannot write %s\n", Path());
        return;
    }
    std::fprintf(file,
                 "# bbport settings (in-game menu: Insert)\n"
                 "upscaler=%s\npreset=%d\nsharpen=%d\nsharpness=%.2f\njitter=%d\n"
                 "reactive=%d\nobject_motion=%d\nreactive_scale=%.2f\nreactive_threshold=%.2f\nreactive_max=%.2f\n"
                 "debug_view=%d\nshow_fps=%d\nfsr4_auto_exposure=%d\nfsr4_invert_jitter=%d\n",
                 UpscalerName(v.upscaler), v.preset.load(), int(v.sharpen.load()),
                 v.sharpness.load(), int(v.jitter.load()), int(v.reactive.load()),
                 int(v.object_motion.load()),
                 v.reactive_scale.load(), v.reactive_threshold.load(), v.reactive_max.load(),
                 v.debug_view.load(), int(v.show_fps.load()),
                 int(v.fsr4_auto_exposure.load()), int(v.fsr4_invert_jitter.load()));
    // Read by patches.py at start.
    std::fprintf(file, "spatial_fsr1=%d\n", int(v.spatial_fsr1.load()));
    for (int e = 0; e < EffectCount; ++e) {
        std::fprintf(file, "%s=%d\n", Effects[e].key, int(v.effects[e].load()));
    }
    std::fprintf(file, "model_lod=%d\noutput_res=%dx%d\n", v.model_lod.load(),
                 OutputWidths[v.output_res], OutputHeights[v.output_res]);
    // Read by run.sh at start.
    std::fprintf(file, "live_resolution=%s\n", v.live_resolution < 0 ? "auto"
                                                  : v.live_resolution ? "1" : "0");
    // TOport: read by run.py at start (environment for the renderer, patches and runtime).
    std::fprintf(file,
                 "order_aa=%s\norder_resolution=%s\ngame_language=%d\nphoto_camera=%d\n"
                 "fast_loading=%d\nfps_limit=%u\npreload_shaders=%d\nui_language=%s\n",
                 OrderAaName(v.order_aa),
                 v.order_resolution == 800 ? "retail"
                 : v.order_resolution == 720 ? "720" : "1080",
                 v.game_language.load(),
                 int(v.photo_camera.load()), int(v.fast_loading.load()), v.fps_limit.load(),
                 int(v.preload_shaders.load()), v.ui_english.load() ? "en" : "pt");
    const int upscaler = v.order_upscaler.load();
    std::fprintf(file, "order_aspect=%s\n", v.order_ultrawide.load() ? "ultrawide" : "ps4");
    std::fprintf(file, "motion_blur=%d\ndof=%d\n", int(v.order_motion_blur.load()),
                 int(v.order_dof.load()));
    std::fprintf(file, "overlay_detail=%d\ndisplay_mode=%d\nscreen_res=%dx%d\n",
                 int(v.overlay_detail.load()), v.display_mode.load(),
                 ScreenWidths[v.screen_res.load()], ScreenHeights[v.screen_res.load()]);
    std::fprintf(file, "order_output=%d\norder_upscaler=%s\n", v.order_output.load(),
                 upscaler == UpscalerFsr3     ? "fsr3"
                 : upscaler == UpscalerFsr4   ? "fsr4"
                 : upscaler == UpscalerFsr411 ? "fsr411"
                 : upscaler == UpscalerOff    ? "off"
                                              : "dlss");
    const bool ok = std::fclose(file) == 0;
    // TOport 0.2.0: every save in the log (menu, F9), with the choices that need a restart.
    std::printf("Settings: %s %s (order_aa=%s order_output=%d fps_limit=%u)\n",
                ok ? "saved" : "FAILED to write", Path(), OrderAaName(v.order_aa),
                v.order_output.load(), v.fps_limit.load());
    std::fflush(stdout);
}

float PresetScale(int preset) {
    static constexpr float scales[PresetCount] = {1.0f, 1.5f, 1.7f, 2.0f, 3.0f};
    return scales[std::clamp(preset, 0, PresetCount - 1)];
}

const char* PresetName(int preset) {
    static constexpr const char* names[PresetCount] = {"Native AA", "Quality", "Balanced",
                                                       "Performance", "Ultra Performance"};
    return names[std::clamp(preset, 0, PresetCount - 1)];
}

const char* UpscalerName(int upscaler) {
    static constexpr const char* names[UpscalerCount] = {"off", "fsr3", "fsr4", "fsr411", "taa", "dlss"};
    return names[std::clamp(upscaler, 0, UpscalerCount - 1)];
}

} // namespace BbSettings
