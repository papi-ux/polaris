#!/usr/bin/env bash
# #798: a Proton game in Steam Linux Runtime gets its Vulkan layers from
# pressure-vessel, which reads the session's VK_IMPLICIT_LAYER_PATH itself.
# pressure-vessel takes only directories from it and skips a manifest file
# without a word (steam-runtime-tools v0.20261007.0: graphics-drivers-vulkan.c,
# _srt_load_vulkan_layers_extended -> load_json_dirs with
# SRT_RESOLVE_FLAGS_MUST_BE_DIRECTORY). It then resolves each library_path
# against the manifest path as written (graphics-drivers-json-based.c,
# srt_base_json_graphics_module_resolve_library_path), as the Vulkan loader
# does. #777's list of manifest files therefore gave the game no layers at all.
#
# The Vulkan loader of a native app reads the same variable: its entries in
# order, and each directory in readdir order, which it does not sort. tmpfs
# returns the newest entry first, so #804's single directory reversed the order
# and put the private WSI last; ffplay -enable_vulkan then picked the Intel GPU
# and the WSI layer aborted in vkCreateDevice. This checks the value the session
# hands both readers, read the way each reads it.
set -euo pipefail

fail() {
  printf 'FAIL: %s\n' "$*" >&2
  exit 1
}

source_dir="${POLARIS_SOURCE_DIR:?}"
runtime_lib="$source_dir/nix/modules/polaris-gamescope-runtime-lib.sh"
work="$(mktemp -d "${TMPDIR:-/tmp}/polaris-gamescope-layers.XXXXXX")"
trap 'chmod -R u+rwX "$work" 2>/dev/null || true; rm -rf "$work"' EXIT
run="$work/run"
mkdir -p "$run"
chmod 700 "$run"

# The private prefix #778 installs: the matching WSI library, its manifest and the reaper.
private="$work/private"
mkdir -p "$private/bin" "$private/lib64" "$private/share/vulkan/implicit_layer.d"
private_lib="$private/lib64/libVkLayer_FROG_gamescope_wsi_x86_64.so"
: >"$private_lib"
: >"$private/bin/gamescopereaper"
chmod +x "$private/bin/gamescopereaper"
manifest="$private/share/vulkan/implicit_layer.d/VkLayer_FROG_gamescope_wsi.x86_64.json"
printf '{"file_format_version":"1.0.0","layer":{"name":"VK_LAYER_FROG_gamescope_wsi_x86_64","type":"GLOBAL","library_path":"%s"}}\n' \
  "$private_lib" >"$manifest"

# The host's other implicit layers, in each form a library_path takes.
system="$work/usr/share/vulkan/implicit_layer.d"
mkdir -p "$system/lib" "$work/usr/lib64" "$work/steam"
: >"$system/lib/librelative.so"
: >"$work/usr/lib64/libmulti.so"
: >"$work/steam/overlay.so"
: >"$work/steam/fossilize.so"
printf '{"layer":{"name":"VK_LAYER_FROG_gamescope_wsi_x86_64","library_path":"/usr/lib64/libVkLayer_FROG_gamescope_wsi_x86_64.so"}}\n' \
  >"$system/VkLayer_FROG_gamescope_wsi.x86_64.json"
printf '{"layer":{"name":"VK_LAYER_FROG_gamescope_wsi_i386","library_path":"/usr/lib/libVkLayer_FROG_gamescope_wsi_i386.so"}}\n' \
  >"$system/VkLayer_FROG_gamescope_wsi.x86.json"
printf '{"layer":{"name":"VK_LAYER_MESA_device_select","library_path":"libVkLayer_MESA_device_select.so"}}\n' \
  >"$system/VkLayer_MESA_device_select.json"
printf '{"file_format_version":"1.0.0","layer":{"name":"VK_LAYER_relative","library_path":"./lib/librelative.so"}}\n' \
  >"$system/relative.json"
printf '{"file_format_version":"1.0.1","layers":[{"name":"VK_LAYER_multi_a","library_path":"../../../lib64/libmulti.so"},{"name":"VK_LAYER_multi_b","library_path":"libmulti_b.so"}]}\n' \
  >"$system/multi.json"
user="$work/home/.local/share/vulkan/implicit_layer.d"
mkdir -p "$user" "$work/extra"
printf '{"layer":{"name":"VK_LAYER_VALVE_steam_overlay_64","library_path":"%s"}}\n' "$work/steam/overlay.so" \
  >"$user/steamoverlay_x86_64.json"
printf '{"layer":{"name":"VK_LAYER_VALVE_steam_fossilize_64","library_path":"%s"}}\n' "$work/steam/fossilize.so" \
  >"$user/steamfossilize_x86_64.json"
# The Vulkan loader also takes a manifest file in VK_IMPLICIT_LAYER_PATH.
printf '{"layer":{"name":"VK_LAYER_named_file","library_path":"libnamed.so"}}\n' >"$work/extra/named-file"

session_layers() {
  bash "$runtime_lib" --session-layers "$manifest" "$@"
}

# Read a VK_IMPLICIT_LAYER_PATH as pressure-vessel does and print one line per
# layer: name, library_path as written, the library it resolves to, and the
# manifest path. A file entry is skipped, as pressure-vessel skips it.
pv_read() {
  python3 -I - "$1" <<'PYREAD'
import json
import os
import sys

for directory in [part for part in sys.argv[1].split(":") if part]:
    if not os.path.isdir(directory):
        continue
    for member in sorted(name for name in os.listdir(directory) if name.endswith(".json")):
        path = os.path.join(directory, member)
        try:
            with open(path) as stream:
                manifest = json.load(stream)
            records = manifest.get("layers", []) or [manifest.get("layer", {})]
        except (OSError, ValueError, AttributeError):
            continue
        for record in records:
            library = record.get("library_path", "")
            resolved = library
            if "/" in library and not library.startswith("/"):
                resolved = os.path.join(os.path.dirname(path), library)
            print("\t".join([record.get("name", ""), library, resolved, path]))
PYREAD
}

layer_names() {
  pv_read "$1" | cut -f1 | paste -sd' ' -
}

# Read a VK_IMPLICIT_LAYER_PATH as the Vulkan loader does: entries in order,
# files and directories alike, and each directory in readdir order, which the
# loader does not sort. Read every directory newest-first, the order tmpfs gave
# on the laptop, so a directory holding more than one manifest shows up.
loader_names() {
  python3 -I - "$1" <<'PYLOADER'
import json
import os
import sys

names = []
for entry in [part for part in sys.argv[1].split(":") if part]:
    if os.path.isdir(entry):
        paths = [os.path.join(entry, name) for name in sorted(os.listdir(entry), reverse=True) if name.endswith(".json")]
    else:
        paths = [entry]
    for path in paths:
        with open(path) as stream:
            manifest = json.load(stream)
        names += [record.get("name", "") for record in manifest.get("layers", []) or [manifest.get("layer", {})]]
print(" ".join(names))
PYLOADER
}

# The checker sees what pressure-vessel saw in the smoke: #777's file list is no layers.
[ -z "$(pv_read "$manifest:$user/steamoverlay_x86_64.json")" ] ||
  fail "the pressure-vessel reader accepted a manifest file"
# ...and what the loader made of #804's single directory: the order reversed.
mkdir -p "$work/one-dir"
ln -s "$manifest" "$work/one-dir/000-VkLayer_FROG_gamescope_wsi.x86_64.json"
ln -s "$system/VkLayer_MESA_device_select.json" "$work/one-dir/001-VkLayer_MESA_device_select.json"
[ "$(loader_names "$work/one-dir")" = "VK_LAYER_MESA_device_select VK_LAYER_FROG_gamescope_wsi_x86_64" ] ||
  fail "the loader reader did not reverse a shared directory: $(loader_names "$work/one-dir")"

# --- Explicit override: the exact selection, as one directory. ---
override="$system:$user:$work/extra/named-file"
value="$(XDG_RUNTIME_DIR="$run" session_layers "$override" "" "" "" "" "" "$work/home")" ||
  fail "the session layers could not be prepared"
# One numbered directory per manifest, in order, all in one content-addressed directory.
check_layout() {
  local list="$1" selection entry n=0
  selection="$(dirname "${list%%:*}")"
  [[ "$selection" =~ ^"$run"/polaris-gamescope-layers/[0-9a-f]{64}$ ]] ||
    fail "the session layers are not in a content-addressed runtime directory: $list"
  [ -d "$selection" ] && [ ! -L "$selection" ] && [ "$(stat -c %a "$selection")" = 700 ] ||
    fail "the selection directory is not private: $selection"
  IFS=: read -r -a entries <<<"$list"
  for entry in "${entries[@]}"; do
    [ "$entry" = "$selection/$(printf '%03d' "$n")" ] || fail "entry $n is $entry, not $selection/$(printf '%03d' "$n")"
    [ -d "$entry" ] && [ ! -L "$entry" ] && [ "$(stat -c %a "$entry")" = 700 ] || fail "$entry is not a private directory"
    [ "$(find "$entry" -mindepth 1 | wc -l)" = 1 ] && [ "$(find "$entry" -mindepth 1 -name '*.json' | wc -l)" = 1 ] ||
      fail "$entry does not hold exactly one manifest: $(ls -A "$entry")"
    n=$((n + 1))
  done
  [ "$(find "$selection" -mindepth 1 -maxdepth 1 | wc -l)" = "$n" ] ||
    fail "the selection directory holds more than the listed entries: $(ls -A "$selection")"
}
check_layout "$value"
selection="$(dirname "${value%%:*}")"
[ "$(stat -c %a "$run/polaris-gamescope-layers")" = 700 ] || fail "the layer root is not private"

expected="VK_LAYER_FROG_gamescope_wsi_x86_64 VK_LAYER_MESA_device_select VK_LAYER_multi_a VK_LAYER_multi_b"
expected+=" VK_LAYER_relative VK_LAYER_VALVE_steam_fossilize_64 VK_LAYER_VALVE_steam_overlay_64 VK_LAYER_named_file"
[ "$(layer_names "$value")" = "$expected" ] ||
  fail "pressure-vessel would load '$(layer_names "$value")', expected '$expected'"
[ "$(loader_names "$value")" = "$expected" ] ||
  fail "a native app's Vulkan loader would load '$(loader_names "$value")', expected '$expected'"

# Exactly one Gamescope WSI, and it is the selected build's.
wsi="$(pv_read "$value" | awk -F'\t' '$1 ~ /^VK_LAYER_FROG_gamescope_wsi/')"
[ "$(printf '%s\n' "$wsi" | wc -l)" = 1 ] || fail "more than one Gamescope WSI layer: $wsi"
[ "$(printf '%s' "$wsi" | cut -f3)" = "$private_lib" ] || fail "the WSI layer is not the private build's: $wsi"

# Every path-named library resolves to the file it names at its original location,
# and a bare soname is left for the library search path.
while IFS=$'\t' read -r name library resolved path; do
  case "$library" in
    */*) [ -f "$resolved" ] || fail "$name's library $library resolves to missing $resolved (manifest $path)" ;;
    *) [ "$resolved" = "$library" ] || fail "$name's soname $library became $resolved" ;;
  esac
done < <(pv_read "$value")

entry() {
  local dir
  IFS=: read -r -a dirs <<<"$value"
  for dir in "${dirs[@]}"; do
    if [ -e "$dir/$1" ] || [ -L "$dir/$1" ]; then printf '%s\n' "$dir/$1"; return; fi
  done
  printf 'missing:%s\n' "$1"
}
# A manifest with a bare-soname library_path is a symlink and still resolves by soname.
device_select="$(entry VkLayer_MESA_device_select.json)"
[ -L "$device_select" ] || fail "the soname manifest is not linked: $device_select"
[ "$(readlink -- "$device_select")" = "$system/VkLayer_MESA_device_select.json" ] ||
  fail "the soname manifest links elsewhere: $(readlink -- "$device_select")"
[ "$(pv_read "$value" | awk -F'\t' '$1 == "VK_LAYER_MESA_device_select" { print $3 }')" = libVkLayer_MESA_device_select.so ] ||
  fail "the linked soname manifest no longer names its soname"
# An absolute library is linked too; a manifest file named without .json gains the suffix.
[ -L "$(entry steamoverlay_x86_64.json)" ] || fail "the absolute-path manifest is not linked"
[ "$(readlink -- "$(entry named-file.json)")" = "$work/extra/named-file" ] || fail "the named manifest file was not carried"
# A relative library path with a slash is a private copy with that path made absolute.
for name in relative.json multi.json; do
  copy="$(entry "$name")"
  [ -f "$copy" ] && [ ! -L "$copy" ] || fail "$name was linked although its library path is relative"
  [ "$(stat -c %a "$copy")" = 600 ] || fail "$name's copy is not private"
done
[ "$(pv_read "$value" | awk -F'\t' '$1 == "VK_LAYER_relative" { print $2 }')" = "$system/./lib/librelative.so" ] ||
  fail "the relative library was not made absolute against its manifest's directory"
[ "$(pv_read "$value" | awk -F'\t' '$1 == "VK_LAYER_multi_b" { print $2 }')" = libmulti_b.so ] ||
  fail "a soname beside a relative path in one manifest changed"
! grep -RqF /usr/lib64/libVkLayer_FROG_gamescope_wsi_x86_64.so "$selection"/ || fail "a stock WSI copy is in the directory"

# --- The same selection reuses the directory; contents stay live. ---
inode="$(stat -c %i "$selection")"
again="$(XDG_RUNTIME_DIR="$run" session_layers "$override" "" "" "" "" "" "$work/home")"
[ "$again" = "$value" ] && [ "$(stat -c %i "$selection")" = "$inode" ] || fail "the same selection did not reuse $selection"
printf '{"layer":{"name":"VK_LAYER_VALVE_steam_overlay_64","library_path":"%s","api_version":"1.4.0"}}\n' \
  "$work/steam/overlay.so" >"$user/steamoverlay_x86_64.json"
[ "$(XDG_RUNTIME_DIR="$run" session_layers "$override" "" "" "" "" "" "$work/home")" = "$value" ] ||
  fail "rewriting a linked manifest in place changed the directory"
grep -qF '"api_version":"1.4.0"' "$(entry steamoverlay_x86_64.json)" || fail "a linked manifest did not stay live"

# A directory that no longer matches exactly is rebuilt, never reused.
ln -sfn "$system/VkLayer_FROG_gamescope_wsi.x86_64.json" "$(entry VkLayer_MESA_device_select.json)"
: >"$selection/999-planted.json"
: >"$(dirname "$(entry relative.json)")/planted.json"
[ "$(XDG_RUNTIME_DIR="$run" session_layers "$override" "" "" "" "" "" "$work/home")" = "$value" ] ||
  fail "the rebuilt directory changed its name"
[ "$(layer_names "$value")" = "$expected" ] || fail "a tampered directory was reused: $(layer_names "$value")"
check_layout "$value"
[ ! -e "$selection/999-planted.json" ] || fail "the planted manifest survived the rebuild"
[ "$(find "$run/polaris-gamescope-layers" -mindepth 1 -maxdepth 1 -type d | wc -l)" = 1 ] ||
  fail "the rebuild left a temporary or stale directory: $(ls -a "$run/polaris-gamescope-layers")"

# --- The default XDG search: the private build first, then every other layer. ---
mkdir -p "$work/add"
printf '{"layer":{"name":"VK_LAYER_added","library_path":"libadded.so"}}\n' >"$work/add/added.json"
default="$(XDG_RUNTIME_DIR="$run" session_layers "" "$work/add" "$work/home/.config" "$work/etc/xdg" \
  "$work/home/.local/share" "$work/usr/share" "$work/home")"
check_layout "$default"
names="$(layer_names "$default")"
[ "$(loader_names "$default")" = "$names" ] || fail "the loader and pressure-vessel disagree on the default order"
[[ "$names" == "VK_LAYER_FROG_gamescope_wsi_x86_64 VK_LAYER_added "* ]] || fail "default search order: $names"
# The host's own /etc/vulkan layers may sit between these; their order is what matters.
[[ "$names" == *"VK_LAYER_VALVE_steam_overlay_64"*"VK_LAYER_MESA_device_select"*"VK_LAYER_relative" ]] ||
  fail "default search lost a host layer or its order: $names"
[ "$(pv_read "$default" | awk -F'\t' '$1 ~ /^VK_LAYER_FROG_gamescope_wsi/' | wc -l)" = 1 ] ||
  fail "default search kept another WSI copy: $names"

# --- Creating a new selection keeps only the three most recently used others. ---
mkdir "$run/polaris-gamescope-layers/.tmp-orphan"
for n in 1 2 3 4 5; do
  printf '{"layer":{"name":"VK_LAYER_round_%s","library_path":"libround.so"}}\n' "$n" >"$work/extra/round-$n.json"
  latest="$(XDG_RUNTIME_DIR="$run" session_layers "$override:$work/extra/round-$n.json" "" "" "" "" "" "$work/home")"
  sleep 0.05
done
remaining="$(find "$run/polaris-gamescope-layers" -mindepth 1 -maxdepth 1 -type d | wc -l)"
[ "$remaining" = 4 ] || fail "the layer root kept $remaining directories, expected 4: $(ls -a "$run/polaris-gamescope-layers")"
[ -d "${latest%%:*}" ] || fail "the current selection was pruned"
[ ! -e "$selection" ] && [ ! -e "$(dirname "${default%%:*}")" ] || fail "the least recently used selections were kept"
[ ! -e "$run/polaris-gamescope-layers/.tmp-orphan" ] || fail "an orphaned build directory was kept"

# --- Fail closed without a private runtime directory, and print nothing. ---
refuse() {
  local why="$1" out
  shift
  if out="$(env "$@" bash "$runtime_lib" --session-layers "$manifest" "$override" "" "" "" "" "" "$work/home" 2>"$work/refuse.log")"; then
    fail "the layers were prepared $why: $out"
  fi
  [ -z "$out" ] || fail "a refusal $why printed '$out'"
  grep -qF 'Cannot prepare the private Vulkan layer directory' "$work/refuse.log" ||
    fail "the refusal $why gave no reason: $(cat "$work/refuse.log")"
}
mkdir -p "$work/shared"
chmod 777 "$work/shared"
refuse "in a world-writable runtime directory" XDG_RUNTIME_DIR="$work/shared"
refuse "for a relative runtime directory" XDG_RUNTIME_DIR=run
refuse "for a missing runtime directory" XDG_RUNTIME_DIR="$work/missing"
mkdir -p "$work/linked-run" "$work/elsewhere"
chmod 700 "$work/linked-run"
ln -s "$work/elsewhere" "$work/linked-run/polaris-gamescope-layers"
refuse "through a linked layer root" XDG_RUNTIME_DIR="$work/linked-run"
[ -z "$(ls -A "$work/elsewhere")" ] || fail "a linked layer root was written through"

printf 'PASS: gamescope session layers as pressure-vessel and the Vulkan loader read them\n'
