#!/usr/bin/env bash
# TOport on Linux: the same launcher window as on Windows (launcher/toport_launcher_win.py),
# with a Python that has Tkinter (from Nix) and the Vulkan driver the Nix build needs.
# Desktop icon: bash testes.sh --atalhos. Settings and saves: ~/projetos/the-order-1886/work.
set -u
RAIZ="${RAIZ:-$HOME/projetos/the-order-1886}"
BB="$RAIZ/bbport-base"
# shellcheck disable=SC1091
[ -f /nix/var/nix/profiles/default/etc/profile.d/nix-daemon.sh ] && source /nix/var/nix/profiles/default/etc/profile.d/nix-daemon.sh
export NIX_PATH="${NIX_PATH:-nixpkgs=channel:nixos-unstable}"
# bb-probe is linked against Nix's Vulkan loader: Nix's Mesa RADV (see iterar-linux.sh).
if [ -z "${VK_DRIVER_FILES:-}" ]; then
    MESA=$(nix-build '<nixpkgs>' -A mesa --no-out-link 2>/dev/null | tail -1)
    [ -n "$MESA" ] && export VK_DRIVER_FILES="$MESA/share/vulkan/icd.d/radeon_icd.x86_64.json"
fi
export BB_DATA_DIR="${BB_DATA_DIR:-$RAIZ/work}"
export BB_GAME_DIR="${BB_GAME_DIR:-$RAIZ/CUSA00785}"
mkdir -p "$RAIZ/work/spirv_rejeitados"
export MESA_SPIRV_LOG_LEVEL="${MESA_SPIRV_LOG_LEVEL:-error}"
export MESA_SPIRV_FAIL_DUMP_PATH="${MESA_SPIRV_FAIL_DUMP_PATH:-$RAIZ/work/spirv_rejeitados}"
cd "$BB" || exit 1
exec nix-shell -p "python3.withPackages (p: [p.tkinter])" --run "python3 launcher/toport_launcher_win.py"
