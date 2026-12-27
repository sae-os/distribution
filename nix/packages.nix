{
  source,
  pkgs,
  toolchain,
  deps,
}:
let
  polaris = builtins.fromJSON (builtins.readFile ../configs/polaris10.json);
  stage = name: sha256:
    let
      file = pkgs.fetchurl {
        url = "https://kernel.googlesource.com/pub/scm/linux/kernel/git/firmware/linux-firmware.git/+/${polaris.revision}/${name}?format=TEXT";
        inherit sha256;
        name = baseNameOf name;
        postFetch = "base64 -d < $out > decoded && mv decoded $out";
      };
    in "install -Dm644 ${file} target/polaris/${name}";
  build =
    firmware:
    toolchain.rustPlatform.buildRustPackage {
      pname = "${deps.packageMetadata.name}-${firmware}";
      inherit (deps.packageMetadata) version;
      src = source;
      cargoDeps = deps.vendor;
      nativeBuildInputs = [
        pkgs.gnumake
        pkgs.nasm
        pkgs.binutils
        pkgs.python3
      ]
      ++ pkgs.lib.optionals (builtins.elem firmware [ "iso" "polaris-iso" ]) deps.isoTools;
      dontFixup = true;
      doCheck = false;
      auditable = false;
      CARGO_NET_OFFLINE = "true";
      buildPhase = ''
        runHook preBuild
        patchShebangs scripts
        python3 - <<'PY'
        import tomllib
        from pathlib import Path
        package = tomllib.loads(Path("sources/kernel/Cargo.toml").read_text())["package"]
        for key, value in tomllib.loads(Path("nix/package.toml").read_text()).items():
            if package[key] != value:
                raise SystemExit(f"stale package metadata for {key}")
        PY
        sha256sum Cargo.lock sources/kernel/Cargo.lock std-library.Cargo.lock > "$TMPDIR/locks"
        make defconfig
        runHook postBuild
      '';
      installPhase = ''
        runHook preInstall
        ${
          if firmware == "polaris-iso" then
            ''
              ${pkgs.lib.concatStringsSep "\n" (pkgs.lib.mapAttrsToList stage polaris.files)}
              make polaris-iso FIRMWARE_OFFLINE=1
              install -Dm644 target/polaris/saeos.iso "$out/saeos.iso"
            ''
          else if firmware == "iso" then
            ''
              make iso
              install -Dm644 target/saeos.iso "$out/saeos.iso"
            ''
          else
            ''
              make install-image BOOT=${firmware} DESTDIR="$out"
            ''
        }
        sha256sum -c "$TMPDIR/locks"
        runHook postInstall
      '';
    };
  firmwareImages = {
    bios = build "bios";
    uefi = build "uefi";
  };
  defaults = builtins.fromTOML (builtins.readFile ../runtime.toml);
in
firmwareImages
// {
  polaris-iso = build "polaris-iso";
  iso = build "iso";
  default = firmwareImages.${defaults.boot.firmware};
}
