#!/usr/bin/env bash
# Linux (Mint na nuvem) counterpart of iterar.sh: NID names -> build -> run the game -> show where it stopped.
# Usage: bash iterar-linux.sh [seconds]   (default 90 s; 0 = no limit)
# Can be started over SSH: the game opens on the machine's own screen (DISPLAY :0, seen through Moonlight).
set -u
RAIZ="${RAIZ:-$HOME/projetos/the-order-1886}"
BB="$RAIZ/bbport-base"
N=$(ls "$RAIZ"/work/run*.log 2>/dev/null | wc -l)
LOG="$RAIZ/work/run$((N + 1)).log"
# shellcheck disable=SC1091
[ -f /nix/var/nix/profiles/default/etc/profile.d/nix-daemon.sh ] && source /nix/var/nix/profiles/default/etc/profile.d/nix-daemon.sh
export NIX_PATH="${NIX_PATH:-nixpkgs=channel:nixos-unstable}"
# Started from SSH there is no display in the environment: use the logged-in desktop.
export DISPLAY="${DISPLAY:-:0}"
export XAUTHORITY="${XAUTHORITY:-$HOME/.Xauthority}"
export BB_WAIT_TRACE="${BB_WAIT_TRACE:-1}" BB_WAIT_TRACE_FILE="$RAIZ/work/esperas_run$((N + 1)).txt"
# The game is built against Nix's Vulkan loader, which does not look in /usr/share/vulkan, and the
# system's RADV needs the system's LLVM and libdrm: use Nix's own Mesa RADV instead.
# BB_MESA_SISTEMA=1 bash iterar-linux.sh -> leaves the driver choice to the loader.
if [ -z "${BB_MESA_SISTEMA:-}" ] && [ -z "${VK_DRIVER_FILES:-}" ]; then
    MESA=$(nix-build '<nixpkgs>' -A mesa --no-out-link 2>/dev/null | tail -1)
    [ -n "$MESA" ] && export VK_DRIVER_FILES="$MESA/share/vulkan/icd.d/radeon_icd.x86_64.json"
fi

python3 "$BB/tools/gen_import_names.py" >/dev/null || exit 1
if ! (cd "$BB" && bash build.sh) >"$RAIZ/work/build.log" 2>&1; then
    grep -iE "error|undefined" "$RAIZ/work/build.log" | head -20
    echo "BUILD FALHOU (work/build.log)"; exit 1
fi
# Same defaults as iterar.sh (see the comments there for the reasons behind each one).
[ -z "${BB_COM_CAMADAS:-}" ] && export VK_LOADER_LAYERS_DISABLE='~implicit~'
[ -z "${BB_SEM_STATS:-}" ] && export BB_FRAME_STATS=1 BB_PERM_TRACE=1
if [ -z "${BB_JANELA:-}" ]; then export BB_FULLSCREEN=1; else export BB_FULLSCREEN=0; fi
[ -z "${BB_COM_UPSCALER:-}" ] && export BB_UPSCALER=none BB_JITTER=0 BB_OBJECT_MOTION=0
export BB_VBLANK_HZ="${BB_VBLANK_HZ:-0}" BB_FPS_LIMIT="${BB_FPS_LIMIT:-60}"
export BB_PIPELINE_CACHE="${BB_PIPELINE_CACHE:-1}"
export BB_TOGGLE_FILE="${BB_TOGGLE_FILE:-$RAIZ/work/toggles.txt}"
printf '%s' "${BB_TOGGLES:-16384}" > "$RAIZ/work/toggles.txt"
mkdir -p "$RAIZ/work/live"; : > "$RAIZ/work/live/skip_shaders.txt"
export BB_LIVE_DIR="${BB_LIVE_DIR:-$RAIZ/work/live}"
mkdir -p "$RAIZ/work/capturas"; rm -f "$RAIZ/work/live/capturar_quadro.req"
export BB_CAPTURE_TRIGGER="${BB_CAPTURE_TRIGGER:-$RAIZ/work/live/capturar_quadro.req}"
export BB_CAPTURE_DIR="${BB_CAPTURE_DIR:-$RAIZ/work/capturas}"
export BB_DMA_TRACE="${BB_DMA_TRACE:-1}"
# RADV (Mesa): a SPIR-V it cannot parse makes spirv_to_nir return NULL and the driver then
# crashes in radv_shader_spirv_to_nir (address 0x40). Log why it was rejected, and keep the
# rejected module in work/spirv_rejeitados/ for spirv-val / spirv-dis.
mkdir -p "$RAIZ/work/spirv_rejeitados"
export MESA_SPIRV_LOG_LEVEL="${MESA_SPIRV_LOG_LEVEL:-error}"
export MESA_SPIRV_FAIL_DUMP_PATH="${MESA_SPIRV_FAIL_DUMP_PATH:-$RAIZ/work/spirv_rejeitados}"
# Validation: Khronos layers from the system (apt install vulkan-validationlayers) or from Nix.
if [ -n "${BB_VALIDACAO:-}" ]; then
    # Khronos validation layers from Nix (the system's would need the system loader).
    VVL=$(nix-build '<nixpkgs>' -A vulkan-validation-layers --no-out-link 2>/dev/null | tail -1)
    [ -n "$VVL" ] && export VK_ADD_LAYER_PATH="$VVL/share/vulkan/explicit_layer.d"
    # The loader's implicit-layer filter would also drop an explicitly enabled layer list.
    unset VK_LOADER_LAYERS_DISABLE
    export VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
    export VK_KHRONOS_VALIDATION_DEBUG_ACTION=VK_DBG_LAYER_ACTION_LOG_MSG
    export VK_KHRONOS_VALIDATION_REPORT_FLAGS=error
    export VK_KHRONOS_VALIDATION_DUPLICATE_MESSAGE_LIMIT=3
    export VK_KHRONOS_VALIDATION_LOG_FILENAME="$RAIZ/work/validacao.txt"
    rm -f "$RAIZ/work/validacao.txt"
fi
echo "=== ${BB_TESTE:-JOGAR} | run$((N + 1)) | $(date '+%d/%m %H:%M:%S') | BB_U16_OFFSETS=${BB_U16_OFFSETS:-1} BB_FPS_LIMIT=$BB_FPS_LIMIT" | tee "$LOG"
# The same launcher as Windows (run.py: TOport approved settings and bbport.ini), so Linux
# runs the game exactly as the release does. BB_LANCADOR=run.sh: the port's plain script.
LANCADOR=(python3 run.py)
[ "${BB_LANCADOR:-run.py}" = run.sh ] && LANCADOR=(bash run.sh)
# The full log goes to the window too (BB_LOG_TELA=0: file only).
if [ "${BB_LOG_TELA:-1}" = 0 ]; then
    cd "$BB" && BB_GAME_DIR="$RAIZ/CUSA00785" BB_DATA_DIR="$RAIZ/work" \
        timeout "${1:-90}" "${LANCADOR[@]}" >>"$LOG" 2>&1
    R=$?
else
    cd "$BB" && BB_GAME_DIR="$RAIZ/CUSA00785" BB_DATA_DIR="$RAIZ/work" \
        timeout "${1:-90}" "${LANCADOR[@]}" 2>&1 | tee -a "$LOG"
    R=${PIPESTATUS[0]}
fi
# timeout ends run.sh; the game (bb-probe) may be left holding RAM/VRAM.
pkill -x bb-probe 2>/dev/null
echo "EXIT $R -> $LOG"
echo "iterar-linux.sh: run.sh terminou com $R" >> "$LOG"
grep -E "^STOP|^API|^Caller|first argument|exception|fault|Unhandled|GPU:|rror" "$LOG" | head -20
grep -vE "^Runtime: (guest thread|semaphore|mapped|direct allocation)" "$LOG" | grep -B12 -m1 "^STOP" | head -14
