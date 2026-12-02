# TOport (The Order: 1886) for Linux: the prebuilt game binaries (build.sh first), run.py, the
# preparation scripts, the Tk launcher (the same window as on Windows) and AMD FSR 4's model, with
# their whole Nix closure and Mesa's Vulkan drivers. `bash packaging/appimage-toport.sh` turns it
# into dist/TOport-x86_64.AppImage; `nix-build packaging/toport.nix` alone gives result/bin/toport.
# Settings, saves, shader caches and the prepared game image: ~/.local/share/toport (BB_DATA_DIR).
{ pkgs ? import <nixpkgs> { }
  # Store paths the prebuilt binaries load libraries from (their RUNPATHs), written by
  # appimage-toport.sh. Nix only finds references to its inputs, and the binaries were built outside.
, runtimePaths ? (if builtins.pathExists ./runtime-paths.nix then import ./runtime-paths.nix else [ ])
}:
let
  lib = pkgs.lib;
  root = ./..;
  assetDirs = [ "scripts" "patches" "fsr4_shaders" "launcher" ];
  wanted = [
    "run.py" "LICENSE" "out" "out/bb-probe" "out/bb-gpu-capabilities" "out/gpu" "out/gpu/libbbgpu.so"
  ] ++ assetDirs;
  src = builtins.path {
    name = "toport-src";
    path = root;
    filter = path: type:
      let rel = lib.removePrefix (toString root + "/") (toString path);
      in (builtins.elem rel wanted
          || lib.any (dir: lib.hasPrefix (dir + "/") rel) assetDirs)
        && !(lib.hasInfix "__pycache__" rel);
  };
  # The launcher is Tk (the Windows launcher's window); Pillow draws the dump's banner art.
  python = pkgs.python3.withPackages (ps: [ ps.tkinter ps.pillow ]);
  # Mesa comes with the package. bbport_vulkan.py adds the host NVIDIA ICD and only its vendor
  # libraries (matching the host's kernel module).
  icds = lib.concatMapStringsSep ":" (name: "${pkgs.mesa}/share/vulkan/icd.d/${name}")
    [ "radeon_icd.x86_64.json" "intel_icd.x86_64.json" ];
  fontsConf = pkgs.writeText "toport-fonts.conf" ''
    <?xml version="1.0"?>
    <!DOCTYPE fontconfig SYSTEM "urn:fontconfig:fonts.dtd">
    <fontconfig>
      <dir>${pkgs.dejavu_fonts}/share/fonts</dir>
      <dir>/usr/share/fonts</dir>
      <dir>/usr/local/share/fonts</dir>
      <dir prefix="xdg">fonts</dir>
      <cachedir prefix="xdg">toport/fontconfig</cachedir>
      <include ignore_missing="yes">${pkgs.fontconfig.out}/etc/fonts/conf.d</include>
    </fontconfig>
  '';
  common = ''
      --set-default FONTCONFIG_FILE ${fontsConf} \
      --set-default LC_ALL C.UTF-8 \
      --prefix LD_LIBRARY_PATH : ${lib.makeLibraryPath [ pkgs.libglvnd pkgs.libx11 pkgs.libxext ]} \
      --set BB_VULKANINFO ${pkgs.vulkan-tools}/bin/vulkaninfo \
      --set BB_PREBUILT 1 \
      --set BB_BUNDLED_VK_DRIVER_FILES ${icds} \
      --prefix PATH : ${lib.makeBinPath [ pkgs.coreutils pkgs.xorg.xrandr pkgs.xdg-utils ]} \
      --run 'export BB_DATA_DIR=''${BB_DATA_DIR:-''${XDG_DATA_HOME:-$HOME/.local/share}/toport}; mkdir -p "$BB_DATA_DIR"' \
  '';
in
pkgs.stdenv.mkDerivation {
  pname = "toport";
  version = "0.2.0";
  inherit src;
  nativeBuildInputs = [ pkgs.makeShellWrapper ];
  buildInputs = map builtins.storePath runtimePaths;
  dontBuild = true;
  dontConfigure = true;
  stripDebugList = [ "share/toport/bin/gpu" ];
  # patchelf (RPATH shrinking) corrupts the non-PIE game binary's symbol versions; it finds its
  # library through $ORIGIN/gpu and its other libraries through the build's RUNPATH.
  dontPatchELF = true;
  installPhase = ''
    runHook preInstall
    d=$out/share/toport
    mkdir -p $d/bin/gpu $out/bin
    cp run.py LICENSE $d/
    cp -r scripts patches fsr4_shaders launcher $d/
    install -m755 out/bb-probe $d/bin/bb-probe
    install -m755 out/bb-gpu-capabilities $d/bin/bb-gpu-capabilities
    install -m755 out/gpu/libbbgpu.so $d/bin/gpu/libbbgpu.so
    # The loading screen's pictures are read next to bb-probe (SDL_GetBasePath).
    cp launcher/loading_*.bmp $d/bin/
    runHook postInstall
  '';
  postFixup = ''
    # bin/toport is a static program (bbport-entry.c) that clears the host's LD_PRELOAD (Steam's
    # overlay) and similar before the wrapper's own dynamic programs start.
    mkdir -p $out/libexec
    gcc -O2 -Wall -Werror -static -L${pkgs.glibc.static}/lib -DTARGET="\"$out/libexec/toport\"" \
      ${./bbport-entry.c} -o $out/bin/toport
    makeShellWrapper ${python}/bin/python3 $out/libexec/toport \
      ${common}      --add-flags "$out/share/toport/launcher/bbport_vulkan.py ${python}/bin/python3 $out/share/toport/launcher/toport_launcher_win.py"
    # The game alone, without the launcher (settings from the data directory's bbport.ini;
    # BB_GAME_DIR=<the dump's folder>).
    makeShellWrapper ${python}/bin/python3 $out/bin/toport-game \
      ${common}      --add-flags "$out/share/toport/launcher/bbport_vulkan.py ${python}/bin/python3 $out/share/toport/run.py"
  '';
  meta.mainProgram = "toport";
}
