#!/usr/bin/env bash
# Builds dist/TOport-x86_64.AppImage: the port's current Linux build (run build.sh first), run.py,
# its scripts, the Tk launcher and FSR 4's model, bundled with their Nix closure (nix-appimage: the
# AppImage mounts its /nix/store with user namespaces). Running it opens the launcher.
# Data (settings, saves, caches, the prepared game image): ~/.local/share/toport (BB_DATA_DIR).
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
[[ -f out/bb-probe && -f out/gpu/libbbgpu.so ]] || { echo 'Build first: bash build.sh' >&2; exit 1; }
[[ -d fsr4_shaders ]] || { echo 'FSR 4 model missing: bash tools/fetch_fsr4_assets.sh' >&2; exit 1; }
root=$PWD
{
    echo '['
    for elf in out/bb-probe out/gpu/libbbgpu.so; do
        readelf -d "$elf" | sed -n 's/.*\[\(.*\)\]/\1/p' | tr ':' '\n'
    done | grep -o '^/nix/store/[^/]*' | sort -u | grep -v -- '-nix-shell$' | sed 's/.*/  "&"/'
    echo ']'
} > packaging/runtime-paths.nix
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
(cd "$work" && nix --extra-experimental-features "nix-command flakes" bundle --impure --bundler github:ralismark/nix-appimage \
    --expr "import $root/packaging/toport.nix {}")
mkdir -p dist
install -m755 "$work/toport.AppImage" dist/TOport-x86_64.AppImage
ls -lh dist/TOport-x86_64.AppImage
