{ pkgs, mirror ? null }:
let
  inherit (pkgs) lib;
  metadata = builtins.fromJSON (builtins.readFile ./generated/sources.json);
  projects = metadata.projects;
  valid = p:
    builtins.match "[a-z][a-z0-9._-]*" p.id != null &&
    builtins.match "[0-9a-f]{40}" p.commit != null &&
    p.parent == null &&
    lib.all (s: builtins.match "[a-zA-Z0-9_][a-zA-Z0-9_.-]*" s != null)
      (lib.splitString "/" p.path) &&
    lib.all (q: p == q || !(lib.hasPrefix (p.path + "/") q.path)) projects;
  fetch = p: pkgs.fetchgit {
    url = if mirror == null then p.remote else mirror + "/" + p.id;
    rev = p.commit;
    inherit (p) hash;
    fetchSubmodules = false;
    name = "saeos-" + p.id + "-" + p.commit;
  };
  install = p: ''
    dest="$out/${p.path}"
    test ! -e "$dest" && test ! -L "$dest" || exit 1
    test "$(realpath -m "$dest")" = "$dest" || exit 1
    mkdir -p "$(dirname "$dest")"
    cp -r --no-preserve=ownership ${fetch p} "$dest"
  '';
in
assert lib.assertMsg (metadata.schema == 1 &&
  metadata.inputs == {
    "manifest.sexp" = builtins.hashFile "sha256" ../manifest.sexp;
    "manifest.lock" = builtins.hashFile "sha256" ../manifest.lock;
  }) "stale sources.json";
assert projects != [] && lib.all valid projects &&
  lib.allUnique (map (p: p.id) projects) && lib.allUnique (map (p: p.path) projects);
pkgs.runCommand "saeos-source" {} ''
  mkdir "$out"
  cp -r ${../.}/. "$out/"
  chmod -R u+w "$out"
  ${lib.concatMapStringsSep "\n" install projects}
''
