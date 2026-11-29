#!/usr/bin/env bash
# Prepare rpmbuild's Source0 from the same pins and ordered patches as the Nix build.
set -euo pipefail
umask 077
export LC_ALL=C GIT_TERMINAL_PROMPT=0
output="$(realpath -m -- "${1:?supply a new source archive path}")"
[[ $# == 1 && ! -e "$output" ]] || exit 2
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
recipe="$root/nix/packages/gamescope-polaris/default.nix"
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT
source_tree="$work/gamescope"
get_revision() {
    local directory="$1" url="$2" revision="$3"
    [[ "$revision" =~ ^[a-f0-9]{40}$ ]]
    git init -q "$directory"
    git -C "$directory" remote add origin "$url"
    git -C "$directory" fetch -q --depth=1 origin "$revision"
    git -C "$directory" checkout -q --detach "$revision"
    [[ "$(git -C "$directory" rev-parse HEAD)" == "$revision" ]]
}
revision="$(sed -nE 's/^  gamescopeRev = "([a-f0-9]{40})";$/\1/p' "$recipe")"
get_revision "$source_tree" https://github.com/ValveSoftware/gamescope.git "$revision"
# These subprojects enter the native build. OpenVR and ReShade's Windows
# toolchain do not. The parent tree supplies the gitlink for each checkout.
git -C "$source_tree" submodule update --init --depth=1 --jobs=4 -- \
    src/reshade subprojects/libdisplay-info subprojects/libliftoff subprojects/vkroots \
    subprojects/wlroots thirdparty/SPIRV-Headers
cd "$source_tree"
mkdir polaris-patches
printf '%s\n' "$revision" > polaris-patches/gamescope-revision
git submodule status | sed -n 's/^ \([0-9a-f]* [^ ]*\).*/\1/p' > polaris-patches/source-revisions
for dep in glm stb; do
    wrap="subprojects/$dep.wrap"
    pin="$(sed -n 's/^revision = //p' "$wrap")"
    # The upstream wrap and the independent Nix fetch must agree.
    nix_pin="$(sed -n "/^  ${dep}Src = /,/^  };/p" "$recipe" | awk -F '"' '/^    rev = / {print $2}')"
    [[ "$pin" == "$nix_pin" ]]
    get_revision "subprojects/$dep" "$(sed -n 's/^url = //p' "$wrap")" "$pin"
    printf '%s subprojects/%s\n' "$pin" "$dep" >> polaris-patches/source-revisions
    cp "subprojects/packagefiles/$dep/meson.build" "subprojects/$dep/meson.build"
done
python3 - "$root" "$recipe" <<'PY'
import runpy
import shutil
import sys
from pathlib import Path
root, recipe = map(Path, sys.argv[1:])
declared = runpy.run_path(str(root / 'scripts/check-nix-patches.py'))['declared_patches']
patches = [(recipe.parent / entry).resolve(strict=True) for entry in declared(recipe.read_text())]
if not patches or len({p.name for p in patches}) != len(patches):
    sys.exit('missing or duplicate gamescope patch declaration')
for patch in patches:
    shutil.copyfile(patch, Path('polaris-patches', patch.name))
Path('polaris-patches/series').write_text(''.join(p.name + '\n' for p in patches))
PY
cp "$root/nix/patches/gamescope/README.md" polaris-patches/README.md
# No Git administrative files, host ownership or checkout dates in the SRPM.
epoch="$(git show -s --format=%ct HEAD)"
tar --directory="$work" --sort=name --mtime="@$epoch" --owner=0 --group=0 \
    --numeric-owner --exclude=.git -cf - gamescope | gzip -n > "$work/source.tar.gz"
mkdir -p "$(dirname -- "$output")"
install -m 0644 "$work/source.tar.gz" "$output"
sha256sum "$output"
