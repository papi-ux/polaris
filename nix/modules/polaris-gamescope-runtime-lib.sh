#!/bin/bash
# Shared gamescope exact-generation ownership helpers.
# Callers must set POLARIS_PROC_ROOT/POLARIS_PROC_NET_UNIX/POLARIS_X11_SOCKET_DIR
# only in tests; production defaults are Linux procfs and the X11 socket directory.

polaris_proc_root() { printf '%s\n' "${POLARIS_PROC_ROOT:-/proc}"; }
polaris_proc_net_unix() { printf '%s\n' "${POLARIS_PROC_NET_UNIX:-/proc/net/unix}"; }
polaris_x11_socket_dir() { printf '%s\n' "${POLARIS_X11_SOCKET_DIR:-/tmp/.X11-unix}"; }

# Cache both classified and unknown banners for the lifetime of this launcher.
declare -A polaris_gamescope_stamps=()
polaris_probe_version() {
  local path="$1" identity key version status=0 token
  local banner='(^|[[:space:]])gamescope version([[:blank:]]|$)' version_token='^[[:blank:]]*([^[:space:]()]+)'
  local gcc_only='^[[:blank:]]*\(gcc[[:blank:]]+[0-9]+([.][0-9]+)+\)[[:blank:]]*$'
  local stamp='[+]polhdr([1-9][0-9]*)$'
  identity="$(stat -Lc '%d:%i:%y:%f' -- "$path")" || return 1
  key="$path:$identity"
  if [[ -v 'polaris_gamescope_stamps[$key]' ]]; then
    gs_stamp="${polaris_gamescope_stamps[$key]}"
  else
    # Some releases print a valid banner on stderr and return nonzero.
    gs_stamp=invalid
    version="$(set -o pipefail; LC_ALL=C timeout -k 1 2 "$path" --version </dev/null 2>&1 | timeout -k 1 3 head -c 4097)" || status=$?
    if (( status != 124 && status != 137 && status != 141 && ${#version} <= 4096 )) && [[ "$version" =~ $banner ]]; then
      version="${version#*"${BASH_REMATCH[0]}"}"
      gs_stamp=unknown
      if [[ "$version" =~ $version_token ]]; then
        token="${BASH_REMATCH[1]}"
        gs_stamp=unstamped
        if [[ "$token" =~ $stamp ]]; then gs_stamp="+polhdr${BASH_REMATCH[1]}"; fi
      elif [[ "$version" =~ $gcc_only ]]; then
        # Fedora 45 prints only its compiler version. This producer gets the
        # same SDR launch flags as a recognized version with no Polaris stamp.
        gs_stamp=unstamped
      fi
    fi
    polaris_gamescope_stamps[$key]="$gs_stamp"
  fi
  if [ "$gs_stamp" = invalid ]; then
    gs_stamp=unknown
    return 1
  fi
  return 0
}

# The companion RPM installs a private prefix. An explicit administrator choice
# wins; a PATH-only installation keeps its existing unclassified producer route.
# This same resolver is called by the native host through --resolve-build below.
polaris_resolve_build() {
  local override="$1" packaged="$2" system="$3" candidate path source parent invalid_override_path=''
  gs='' gs_source='' gs_stamp=unknown gs_diagnostic='' gs_manifest=''
  for source in override packaged PATH; do
    case "$source" in
      override) candidate="$override" ;;
      packaged) candidate="$packaged" ;;
      PATH) candidate="$system" ;;
    esac
    [ -n "$candidate" ] || continue
    path="$candidate"
    if [[ "$path" != */* ]]; then
      path="$(PATH="${gs_lookup_path-${PATH:-}}" type -P -- "$path")" || path=''
    fi
    local reason="does not name an executable file"
    if [ -f "$path" ] && [ -x "$path" ]; then
      path="$(realpath -e -- "$path")" || path=''
      # The marker is four whitespace-delimited fields. Refuse an unrecordable
      # executable before starting it.
      reason="cannot be recorded in the process marker"
      if [[ -n "$path" && "$path" != *[[:space:]]* ]]; then
        reason="did not report a gamescope version banner"
        if polaris_probe_version "$path"; then
          gs="$path"
        elif [[ "$source" = PATH && "$path" != "$invalid_override_path" && ( "${path##*/}" = gamescope || "${path##*/}" = .gamescope-wrapped ) ]]; then
          gs="$path"
        fi
      fi
    fi
    if [ -n "$gs" ]; then
      gs_source="$source"
      break
    fi
    if [ "$source" = override ]; then
      gs_diagnostic="POLARIS_GAMESCOPE_BIN='$override' $reason"
      invalid_override_path="$path"
    elif [[ "$source" == packaged ]]; then
      # stat on the binary also fails when a parent lacks search permission.
      # Work back to the first directory the login can see but cannot enter.
      parent="$path"
      while [[ "$parent" == */* && "$parent" != / ]]; do
        parent="${parent%/*}"
        if [[ -d "$parent" && ! -x "$parent" ]]; then
          gs_diagnostic+="${gs_diagnostic:+; }Cannot traverse $parent to reach the packaged Gamescope. Check the Polaris KMS package and directory permissions."
          break
        fi
      done
    fi
  done
  if [ -n "$gs_diagnostic" ]; then
    gs_diagnostic+="; fallback: ${gs_source:-none}${gs:+ $gs}"
  fi
  local bin="${gs%/*}"
  if [[ "$gs_stamp" == +polhdr* && "$bin" != /usr/bin && "$bin" != /bin ]]; then
    gs_manifest="${bin%/bin}/share/vulkan/implicit_layer.d/VkLayer_FROG_gamescope_wsi.$(uname -m).json"
  fi
}

polaris_select_session_build() {
  if [ -n "${POLARIS_SESSION_GAMESCOPE:-}" ]; then
    # Polaris pinned this canonical path before the wrapper changed its PATH.
    polaris_resolve_build '' '' "$POLARIS_SESSION_GAMESCOPE"
    gs_source=session
    [ "$gs" = "$POLARIS_SESSION_GAMESCOPE" ] || gs=''
  else
    polaris_resolve_build "${POLARIS_GAMESCOPE_BIN:-}" /usr/libexec/polaris/gamescope/bin/gamescope "$(type -P gamescope || true)"
  fi
}

polaris_session_build() {
  polaris_select_session_build
  [ -z "$gs_diagnostic" ] || printf '%s: %s\n' "$1" "$gs_diagnostic" >&2
  [ -n "$gs" ] || { echo "$1: no gamescope executable available" >&2; return 1; }
  gs_hdr=0
  if [ "$2" = 1 ] && [[ "$gs_stamp" == +polhdr* ]]; then gs_hdr=1; fi
  local bin="${gs%/*}" layers
  gs_child_env=()
  gs_child_unset=()
  if [ -n "$gs_manifest" ]; then
    gs_child_unset=(-u DISABLE_GAMESCOPE_WSI)
    layers="$(polaris_private_layers "$gs_manifest" "${VK_IMPLICIT_LAYER_PATH:-}" "${VK_ADD_IMPLICIT_LAYER_PATH:-}" \
      "${XDG_CONFIG_HOME:-}" "${XDG_CONFIG_DIRS:-}" "${XDG_DATA_HOME:-}" "${XDG_DATA_DIRS:-}" "${HOME:-}")" || {
      echo "$1: could not select matching private gamescope WSI manifest $gs_manifest" >&2
      return 1
    }
    gs_child_env+=("PATH=$bin${PATH:+:$PATH}" "POLARIS_SESSION_GAMESCOPE=$gs" "POLARIS_SESSION_GAMESCOPE_REAPER=$bin/gamescopereaper"
                   "VK_IMPLICIT_LAYER_PATH=$layers")
  fi
  printf '%s: gamescope=%s source=%s stamp=%s HDR-request=%s --hdr-enabled=%s WSI=%s\n' \
    "$1" "$gs" "$gs_source" "$gs_stamp" "$2" "$gs_hdr" "${gs_manifest:-system}" >&2
}

# The Fedora loader can enumerate a duplicate name when there are *three*
# copies (private, user, system), so the session gets an explicit selection in
# loader order: the matching private WSI manifests, then every other implicit
# layer, without other Gamescope WSI copies.
#
# The selection is handed over as directories, because Steam Linux Runtime's
# pressure-vessel reads VK_IMPLICIT_LAYER_PATH as directories only and skips a
# manifest file without a word (steam-runtime-tools v0.20261007.0,
# _srt_load_vulkan_layers_extended -> load_json_dirs). A list of files left a
# Proton game with no implicit layers at all (#798).
#
# Each manifest gets a numbered directory of its own, and the variable lists
# them in order. The Vulkan loader reads a directory in readdir order without
# sorting, and tmpfs returns the newest entry first, so one shared directory
# reversed the order for native apps: the private WSI came last, the NVIDIA
# and device_select layers changed places, ffplay picked the Intel GPU, and the
# WSI layer aborted in its vkCreateDevice. Both the loader and pressure-vessel
# walk the list in order, and a directory of one manifest has only one order.
#
# Each entry is an absolute symlink to the original manifest, so its contents
# stay live. Both pressure-vessel and the Vulkan loader resolve a relative
# library_path against the manifest path as written, so a manifest whose
# library_path is relative with a slash is copied instead, with that path made
# absolute against its original directory.
#
# The directories live in $XDG_RUNTIME_DIR/polaris-gamescope-layers/<sha256>/,
# named by the SHA-256 of the selection, so sessions with the same layers share
# them. They are reused only when they match exactly, stay after the session
# (tmpfs, cleared at logout), and creating a new selection keeps only the three
# most recently used others. It prints nothing but the list, which only the
# session's environment names; the desktop's environment is never changed.
polaris_private_layers() {
  python3 -I - "$@" <<'PYLAYERS'
import fcntl
import hashlib
import json
import os
import shutil
import stat
import sys
import tempfile
from pathlib import Path

private, override, added, config_home, config_dirs, data_home, data_dirs, home = sys.argv[1:]
private = Path(private)
family = "VK_LAYER_FROG_gamescope_wsi"

def manifests(entry):
    path = Path(entry)
    if path.is_dir():
        return sorted(path.glob("*.json"))
    return [path] if path.is_file() else []

def layers(path):
    with path.open() as stream:
        manifest = json.load(stream)
    return manifest.get("layers", []) or [manifest.get("layer", {})]

def is_wsi(name):
    return name == family or name.startswith(family + "_")

def entries(value):
    return [part for part in value.split(os.pathsep) if part]

# #778 installs the matching libraries and absolute reaper path in this
# prefix. Never substitute a system library for a broken private manifest.
prefix = private.parents[3].resolve()
reaper = prefix / "bin/gamescopereaper"
if not reaper.is_file() or not os.access(reaper, os.X_OK):
    sys.exit("Missing private Gamescope reaper: " + str(reaper))
selected = []
names = set()
for path in [private, *sorted(private.parent.glob("VkLayer_FROG_gamescope_wsi.*.json"))]:
    if path in selected:
        continue
    try:
        records = [(record["name"], Path(record["library_path"])) for record in layers(path)]
    except (OSError, ValueError, KeyError, TypeError, AttributeError) as error:
        sys.exit(f"Cannot read private Gamescope WSI manifest {path}: {error}")
    for name, library in records:
        if not is_wsi(name) or name in names or not library.is_absolute() or not library.is_file():
            sys.exit("Invalid private Gamescope WSI manifest: " + str(path))
        if not library.resolve().is_relative_to(prefix):
            sys.exit("Gamescope WSI library is outside its private prefix: " + str(library))
        names.add(name)
    selected.append(path)
private_count = len(selected)

search = entries(override)
if not search:
    search = entries(added)
    roots = [config_home or home + "/.config", *entries(config_dirs or "/etc/xdg"), "/etc",
             data_home or home + "/.local/share", *entries(data_dirs or "/usr/local/share:/usr/share")]
    search.extend(str(Path(root) / "vulkan/implicit_layer.d") for root in roots)
for entry in search:
    for path in manifests(entry):
        if path in selected:
            continue
        try:
            if any(is_wsi(record.get("name", "")) for record in layers(path)):
                continue
        except (OSError, ValueError, AttributeError, TypeError):
            continue
        selected.append(path)

def fail(reason):
    sys.exit("Cannot prepare the private Vulkan layer directory: " + reason)

def absolute_copy(path):
    """Return None when the manifest still works through a symlink, otherwise
    the bytes of a copy whose relative library paths are made absolute."""
    with path.open("rb") as stream:
        manifest = json.loads(stream.read())
    changed = False
    for record in manifest.get("layers", []) or [manifest.get("layer", {})]:
        library = record.get("library_path")
        if isinstance(library, str) and "/" in library and not library.startswith("/"):
            record["library_path"] = os.path.join(os.path.dirname(path), library)
            changed = True
    return (json.dumps(manifest, indent=2) + "\n").encode() if changed else None

width = max(3, len(str(len(selected))))
links = []
for path in selected:
    target = os.path.abspath(path)
    try:
        data = absolute_copy(Path(target))
    except (OSError, ValueError, AttributeError, TypeError) as error:
        if len(links) < private_count:
            fail(f"cannot read {target}: {error}")
        continue
    name = os.path.basename(target)
    links.append((f"{len(links):0{width}d}", name if name.endswith(".json") else name + ".json", target, data))
digest = hashlib.sha256(json.dumps(["polaris-gamescope-layers/2", [
    [sub, name, target, None if data is None else hashlib.sha256(data).hexdigest()]
    for sub, name, target, data in links]]).encode()).hexdigest()

uid = os.getuid()
runtime = os.environ.get("XDG_RUNTIME_DIR", "")
strict = not runtime
if strict:
    runtime = f"/run/user/{uid}"
try:
    info = os.stat(runtime)
except OSError as error:
    fail(f"no runtime directory {runtime}: {error}")
if (not os.path.isabs(runtime) or not stat.S_ISDIR(info.st_mode) or info.st_uid != uid
        or info.st_mode & 0o022 or (strict and stat.S_IMODE(info.st_mode) != 0o700)):
    fail(f"{runtime} is not this user's private runtime directory")
root = os.path.join(runtime, "polaris-gamescope-layers")
try:
    os.mkdir(root, 0o700)
    os.chmod(root, 0o700)
except FileExistsError:
    pass
except OSError as error:
    fail(f"cannot create {root}: {error}")
info = os.lstat(root)
if not stat.S_ISDIR(info.st_mode) or info.st_uid != uid or stat.S_IMODE(info.st_mode) & 0o077:
    fail(f"{root} is not a private directory of this user")
final = os.path.join(root, digest)

def private_dir(path):
    info = os.lstat(path)
    return stat.S_ISDIR(info.st_mode) and info.st_uid == uid and stat.S_IMODE(info.st_mode) == 0o700

def matches(directory):
    try:
        if not private_dir(directory) or sorted(os.listdir(directory)) != [sub for sub, _, _, _ in links]:
            return False
        for sub, name, target, data in links:
            if not private_dir(os.path.join(directory, sub)) or os.listdir(os.path.join(directory, sub)) != [name]:
                return False
            member = os.path.join(directory, sub, name)
            info = os.lstat(member)
            if info.st_uid != uid:
                return False
            if data is None:
                if not stat.S_ISLNK(info.st_mode) or os.readlink(member) != target:
                    return False
                continue
            if not stat.S_ISREG(info.st_mode) or stat.S_IMODE(info.st_mode) & 0o022:
                return False
            with os.fdopen(os.open(member, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC), "rb") as stream:
                if stream.read() != data:
                    return False
        return True
    except OSError:
        return False

def prune():
    """Bound the directory: keep the three most recently used other selections,
    so a session still running with an earlier one keeps its layers."""
    others = []
    for name in os.listdir(root):
        member = os.path.join(root, name)
        try:
            info = os.lstat(member)
        except FileNotFoundError:
            continue
        if member == final or not stat.S_ISDIR(info.st_mode) or info.st_uid != uid:
            continue
        if name.startswith((".tmp-", ".stale-")):
            shutil.rmtree(member, ignore_errors=True)
        elif len(name) == 64 and all(c in "0123456789abcdef" for c in name):
            others.append((info.st_mtime_ns, member))
    for _, member in sorted(others, reverse=True)[3:]:
        shutil.rmtree(member, ignore_errors=True)

try:
    lock = os.open(os.path.join(root, ".lock"), os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600)
    fcntl.flock(lock, fcntl.LOCK_EX)
    if matches(final):
        os.utime(final)
    else:
        build = tempfile.mkdtemp(prefix=".tmp-", dir=root)
        for sub, name, target, data in links:
            os.mkdir(os.path.join(build, sub), 0o700)
            os.chmod(os.path.join(build, sub), 0o700)
            member = os.path.join(build, sub, name)
            if data is None:
                os.symlink(target, member)
            else:
                with os.fdopen(os.open(member, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW | os.O_CLOEXEC,
                                       0o600), "wb") as stream:
                    stream.write(data)
        os.chmod(build, 0o700)
        if os.path.lexists(final):
            info = os.lstat(final)
            if not stat.S_ISDIR(info.st_mode) or info.st_uid != uid:
                fail(f"{final} is not a directory of this user")
            os.rename(final, os.path.join(tempfile.mkdtemp(prefix=".stale-", dir=root), digest))
        os.rename(build, final)
        prune()
except OSError as error:
    fail(str(error))
print(os.pathsep.join(os.path.join(final, sub) for sub, _, _, _ in links), end="")
PYLAYERS
}

if [[ "${BASH_SOURCE[0]}" == "$0" && "${1:-}" == --session-layers && "$#" == 9 ]]; then
  polaris_private_layers "${@:2}"
  exit $?
fi

# The native service retains this selection by executable identity and mtime.
# NUL-delimited data is read as data, including diagnostics; it is never sourced.
if [[ "${BASH_SOURCE[0]}" == "$0" && "${1:-}" == --resolve-build && "$#" == 4 ]]; then
  # Native code supplies all candidate paths. Keep coreutils reachable even if
  # the host uses a games-only PATH for applications.
  gs_lookup_path="${PATH:-}"
  PATH="$gs_lookup_path:/usr/bin:/bin"
  polaris_resolve_build "$2" "$3" "$4"
  printf '%s\0' "$gs" "$gs_source" "$gs_stamp" "$gs_diagnostic" "$gs_manifest"
  exit 0
fi

polaris_read_process_stat_fields() {
  local pid="$1" stat rest
  [ -r "$(polaris_proc_root)/$pid/stat" ] || return 1
  IFS= read -r stat <"$(polaris_proc_root)/$pid/stat" || return 1
  case "$stat" in
    *') '*) rest="${stat##*) }" ;;
    *) return 1 ;;
  esac
  # shellcheck disable=SC2206
  local fields=( $rest )
  [ "${#fields[@]}" -ge 20 ] || return 1
  POLARIS_PROCESS_STATE="${fields[0]}"
  POLARIS_PROCESS_PPID="${fields[1]}"
  POLARIS_PROCESS_PGID="${fields[2]}"
  POLARIS_PROCESS_SESSION_ID="${fields[3]}"
  POLARIS_PROCESS_START_TIME="${fields[19]}"
  case "$POLARIS_PROCESS_STATE" in
    [A-Za-z]) ;;
    *) return 1 ;;
  esac
  case "$POLARIS_PROCESS_PPID:$POLARIS_PROCESS_PGID:$POLARIS_PROCESS_SESSION_ID:$POLARIS_PROCESS_START_TIME" in
    *[!0-9:]*|:*|*:) return 1 ;;
  esac
  [ "$POLARIS_PROCESS_START_TIME" != 0 ]
}

polaris_process_fields() {
  polaris_read_process_stat_fields "$1" || return 1
  [ "$POLARIS_PROCESS_PGID" -gt 1 ] 2>/dev/null \
    && [ "$POLARIS_PROCESS_SESSION_ID" -gt 1 ] 2>/dev/null
}

# An executable with a nonstandard name is accepted only as the confirmed
# selection. Never run --version on a path obtained from a PID or marker.
gs=''
polaris_selected_executable() {
  if [ -z "$gs" ]; then polaris_select_session_build; fi
  [ -n "$gs" ] && polaris_gamescope_executables_match "$gs" "$1"
}

polaris_read_marker() {
  local marker="$1" extra executable_name
  # Check readability first — bash still prints "No such file" for <"$missing"
  # even when the whole command redirects stderr.
  [ -r "$marker" ] || return 1
  read -r POLARIS_MARKER_PID POLARIS_MARKER_START_TIME POLARIS_MARKER_ROLE POLARIS_MARKER_EXECUTABLE extra <"$marker" || return 1
  [ -z "${extra:-}" ] || return 1
  case "$POLARIS_MARKER_PID:$POLARIS_MARKER_START_TIME" in
    *[!0-9:]*|0:*|:*|*:) return 1 ;;
  esac
  case "$POLARIS_MARKER_ROLE" in
    ''|*[!a-z-]*) return 1 ;;
  esac
  case "$POLARIS_MARKER_EXECUTABLE" in
    /*) ;;
    *) return 1 ;;
  esac
  executable_name="${POLARIS_MARKER_EXECUTABLE##*/}"
  case "$executable_name" in
    gamescope|.gamescope-wrapped) ;;
    *) polaris_selected_executable "$POLARIS_MARKER_EXECUTABLE" || return 1 ;;
  esac
}

polaris_headless_gamescope_pid() {
  local pid="$1" arg first=1 executable="" backend=0 previous=""
  local exe_path exe_name
  exe_path="$(readlink "$(polaris_proc_root)/$pid/exe" 2>/dev/null)" || return 1
  exe_name="${exe_path##*/}"
  polaris_selected_executable "$exe_path" || return 1
  while IFS= read -r arg; do
    if [ "$first" = 1 ]; then
      executable="$arg"
      first=0
    elif [ "$arg" = -- ]; then
      break
    elif [ "$arg" = "--backend=headless" ] || { [ "$previous" = "--backend" ] && [ "$arg" = headless ]; }; then
      backend=1
    fi
    previous="$arg"
  done < <(tr '\0' '\n' <"$(polaris_proc_root)/$pid/cmdline" 2>/dev/null) || return 1
  [ "$backend" = 1 ] || return 1
  if [ "${executable##*/}" != gamescope ] || [[ "$exe_name" != gamescope && "$exe_name" != .gamescope-wrapped ]]; then
    [ "$executable" = "$exe_path" ] || return 1
  fi
  POLARIS_GAMESCOPE_EXECUTABLE="$exe_path"
}

# Gamescope 3.16 does not exec the command after `--` as its direct child.
# It starts gamescopereaper, which becomes a subreaper and then starts the
# primary command. Keep that process explicit in the ownership chain: treating
# the command wrapper as a direct Gamescope child rejects the normal upstream
# launch shape and makes Gamescope enter its unsafe primary-child shutdown.
polaris_gamescope_reaper_pid() {
  local pid="$1" arg first=1 executable=""
  local exe_path exe_name
  exe_path="$(readlink "$(polaris_proc_root)/$pid/exe" 2>/dev/null)" || return 1
  exe_name="${exe_path##*/}"
  case "$exe_name" in
    gamescopereaper|.gamescopereaper-wrapped) ;;
    *) return 1 ;;
  esac
  while IFS= read -r arg; do
    if [ "$first" = 1 ]; then
      executable="${arg##*/}"
      first=0
      break
    fi
  done < <(tr '\0' '\n' <"$(polaris_proc_root)/$pid/cmdline" 2>/dev/null) || return 1
  case "$executable" in
    gamescopereaper|.gamescopereaper-wrapped) ;;
    *) return 1 ;;
  esac
  # Consumed by the session helper after sourcing this library.
  # shellcheck disable=SC2034
  POLARIS_GAMESCOPE_REAPER_EXECUTABLE="$exe_path"
}

# Nix wrapProgram: /proc/pid/exe may be ".../bin/gamescope" or
# ".../bin/.gamescope-wrapped" depending on when we sample.
polaris_gamescope_executables_match() {
  local a="$1" b="$2" an bn
  [ "$a" = "$b" ] && return 0
  an="${a##*/}"
  bn="${b##*/}"
  case "$an:$bn" in
    gamescope:.gamescope-wrapped|.gamescope-wrapped:gamescope)
      [ "${a%/*}" = "${b%/*}" ]
      return
      ;;
  esac
  return 1
}

polaris_validate_process_generation() {
  local pid="$1" start_time="$2" expected_executable="$3"
  polaris_process_fields "$pid" || return 1
  [ "$POLARIS_PROCESS_START_TIME" = "$start_time" ] || return 1
  polaris_headless_gamescope_pid "$pid" || return 1
  polaris_gamescope_executables_match "$POLARIS_GAMESCOPE_EXECUTABLE" "$expected_executable"
}

polaris_validate_marker() {
  local marker="$1" expected_role="${2:-}"
  polaris_read_marker "$marker" || return 1
  [ -z "$expected_role" ] || [ "$POLARIS_MARKER_ROLE" = "$expected_role" ] || return 1
  polaris_validate_process_generation "$POLARIS_MARKER_PID" "$POLARIS_MARKER_START_TIME" "$POLARIS_MARKER_EXECUTABLE"
}

polaris_process_has_argument() {
  local marker="$1" expected_role="$2" wanted="$3" arg
  polaris_validate_marker "$marker" "$expected_role" || return 1
  while IFS= read -r arg; do
    [ "$arg" != -- ] || break
    [ "$arg" = "$wanted" ] && return 0
  done < <(tr '\0' '\n' <"$(polaris_proc_root)/$POLARIS_MARKER_PID/cmdline" 2>/dev/null)
  return 1
}

polaris_idle_matches_session() {
  local marker="$1" selected="$2" request="$3" hdr_flag="$4" actual=0
  polaris_validate_marker "$marker" idle || return 1
  polaris_gamescope_executables_match "$selected" "$POLARIS_MARKER_EXECUTABLE" || return 1
  [ "$request" = "$hdr_flag" ] || return 1
  if polaris_process_has_argument "$marker" idle --hdr-enabled; then actual=1; fi
  [ "$actual" = "$request" ]
}

polaris_write_marker_for_pid() (
  local marker="$1" pid="$2" role="$3" marker_tmp='' lock_bin="${POLARIS_FLOCK_BIN:-flock}"
  umask 077
  trap 'rm -f "${marker_tmp:-}"' EXIT
  if [ "${POLARIS_GAMESCOPE_LOCK_HELD:-0}" != 1 ]; then
    exec 9>>"${marker%/*}/polaris-gamescope.lock" || return 1
    "$lock_bin" -x 9 || return 1
  fi
  for _ in $(seq 1 100); do
    if polaris_process_fields "$pid" && polaris_headless_gamescope_pid "$pid"; then
      local start_time="$POLARIS_PROCESS_START_TIME" executable_path="$POLARIS_GAMESCOPE_EXECUTABLE"
      [ -z "$gs" ] || polaris_gamescope_executables_match "$gs" "$executable_path" || return 1
      if polaris_validate_marker "$marker"; then
        [ "$POLARIS_MARKER_PID" = "$pid" ] \
          && [ "$POLARIS_MARKER_START_TIME" = "$start_time" ] \
          && [ "$POLARIS_MARKER_ROLE" = "$role" ] \
          && [ "$POLARIS_MARKER_EXECUTABLE" = "$executable_path" ]
        return
      fi
      # umask already 077 for this subshell function; avoid nested (..) so
      # SC2030/SC2031 do not treat marker_tmp as subshell-local vs other helpers.
      marker_tmp="$marker.tmp.$$"
      printf '%s %s %s %s\n' "$pid" "$start_time" "$role" "$executable_path" >"$marker_tmp" || return 1
      # Explicit status: set -e is ignored when this function is used in if/||.
      mv -f "$marker_tmp" "$marker" || return 1
      marker_tmp=''
      return 0
    fi
    sleep 0.02
  done
  return 1
)

polaris_pid_is_descendant() {
  local candidate="$1" root="$2" depth=0
  while [ "$candidate" -gt 0 ] 2>/dev/null && [ "$depth" -lt 256 ]; do
    [ "$candidate" = "$root" ] && return 0
    polaris_process_fields "$candidate" || return 1
    candidate="$POLARIS_PROCESS_PPID"
    depth=$((depth + 1))
  done
  return 1
}

polaris_socket_inode() {
  local wanted="$1" inode path found="" state
  # /proc/net/unix columns: num ref protocol flags type state inode path …
  # Prefer a unique pathname match. If duplicate rows exist (unlinked
  # predecessor + live bind), pick the single live listening inode (state 01).
  local -a candidates=()
  while read -r _ _ _ _ _ state inode path _; do
    [ "$path" = "$wanted" ] || continue
    case "$inode" in ''|*[!0-9]*) continue ;; esac
    candidates+=("$inode:$state")
    if [ -z "$found" ]; then
      found="$inode"
    elif [ "$found" != "$inode" ]; then
      found=""
      break
    fi
  done <"$(polaris_proc_net_unix)" 2>/dev/null
  if [ -n "$found" ]; then
    printf '%s\n' "$found"
    return 0
  fi
  found=""
  local entry ino st
  for entry in "${candidates[@]+"${candidates[@]}"}"; do
    ino="${entry%%:*}"
    st="${entry##*:}"
    case "$st" in
      01|1) ;;
      *) continue ;;
    esac
    if [ -z "$found" ]; then
      found="$ino"
    elif [ "$found" != "$ino" ]; then
      return 1
    fi
  done
  [ -n "$found" ] || return 1
  printf '%s\n' "$found"
}

polaris_pid_holds_inode() {
  local pid="$1" inode="$2" fd target
  for fd in "$(polaris_proc_root)/$pid/fd"/*; do
    [ -L "$fd" ] || continue
    target="$(readlink "$fd" 2>/dev/null || true)"
    [ "$target" = "socket:[$inode]" ] && return 0
  done
  return 1
}

polaris_process_tree_holds_inode() {
  local root="$1" inode="$2" process pid
  # Root itself is authoritative (gamescope holds gamescope-0).
  polaris_pid_holds_inode "$root" "$inode" && return 0
  for process in "$(polaris_proc_root)"/[0-9]*; do
    [ -d "$process" ] || continue
    pid="${process##*/}"
    case "$pid" in ''|*[!0-9]*) continue ;; esac
    if { polaris_pid_is_descendant "$pid" "$root" || polaris_pid_related_to_root "$pid" "$root"; } \
        && polaris_pid_holds_inode "$pid" "$inode"; then
      return 0
    fi
  done
  return 1
}

polaris_marker_owns_socket() {
  local marker="$1" socket="$2" expected_role="${3:-}" inode
  polaris_validate_marker "$marker" "$expected_role" || return 1
  inode="$(polaris_socket_inode "$socket")" || return 1
  polaris_process_tree_holds_inode "$POLARIS_MARKER_PID" "$inode"
}

# True (0) when $1 is missing or has no live holder — safe to unlink.
# False (1) when a live process holds the socket, ownership metadata is
# unavailable, or the pathname is ambiguous.
polaris_socket_is_orphan() {
  local socket="$1" inode path count=0 proc_net_unix
  [ -e "$socket" ] || return 0
  proc_net_unix="$(polaris_proc_net_unix)"
  # Unknown ownership is not evidence of an orphan. Destructive reclaim must
  # fail closed when the kernel socket table cannot be read.
  [ -r "$proc_net_unix" ] || return 1
  while read -r _ _ _ _ _ _ inode path _; do
    [ "$path" = "$socket" ] || continue
    case "$inode" in ''|*[!0-9]*) continue ;; esac
    count=$((count + 1))
  done <"$proc_net_unix"
  # Any kernel row means the socket is still referenced. Its fd holder may be
  # hidden by procfs permissions, so only a path with no row is reclaimable.
  [ "$count" -eq 0 ]
}

polaris_wayland_lock_is_stable() {
  local lock="$1" fd_identity path_identity
  [ ! -L "$lock" ] || return 1
  fd_identity="$(stat -Lc '%d:%i:%u' "/proc/$BASHPID/fd/8" 2>/dev/null)" || return 1
  path_identity="$(stat -Lc '%d:%i:%u' "$lock" 2>/dev/null)" || return 1
  [ "$fd_identity" = "$path_identity" ]
}

# Fail closed only if an older producer still holds an unlinked lock inode
# with the same pathname. Unreadable/racy FDs (pipes, gone PIDs) are not
# evidence of a deleted holder — treating them as fail-closed left orphan
# gamescope-* sockets forever and stuck polaris in start-pre.
polaris_wayland_lock_has_no_deleted_holder() {
  local lock="$1" owner proc_root process process_owner target offset seen=0
  local -a fds=()
  owner="$(stat -Lc '%u' "$lock" 2>/dev/null)" || return 1
  proc_root="$(polaris_proc_root)"
  [ -d "$proc_root" ] && [ -r "$proc_root" ] && [ -x "$proc_root" ] || return 1
  for process in "$proc_root"/[0-9]*; do
    [ -d "$process" ] || continue
    seen=1
    process_owner="$(stat -Lc '%u' "$process" 2>/dev/null)" || continue
    [ "$process_owner" = "$owner" ] || continue
    [ -d "$process/fd" ] || continue
    fds=("$process"/fd/*)
    # GNU coreutils is already required by the Linux/Nix callers. Bound argv
    # size and avoid a subprocess per FD; NUL records preserve literal targets,
    # including whitespace/newlines. Failed reads emit no record, so keep the
    # successful records even when another FD in the batch vanished/is hidden.
    for ((offset = 0; offset < ${#fds[@]}; offset += 64)); do
      while IFS= read -r -d '' target; do
        [ "$target" != "$lock (deleted)" ] || return 1
      done < <(readlink -z -- "${fds[@]:offset:64}" 2>/dev/null)
    done
  done
  [ "$seen" = 1 ] || return 1
  polaris_lock_table_shows_no_hidden_deleted_lock "$lock"
}

# True (0) when pid's fd table reads in full and none of its links is
# "$lock (deleted)". A hidden table or link is not a proof either way.
polaris_lock_holder_fds_name_no_deleted_lock() {
  local pid="$1" lock="$2" proc_root fd target
  case "$pid" in ''|*[!0-9]*) return 1 ;; esac
  proc_root="$(polaris_proc_root)"
  [ -d "$proc_root/$pid/fd" ] && [ -r "$proc_root/$pid/fd" ] && [ -x "$proc_root/$pid/fd" ] || return 1
  for fd in "$proc_root/$pid"/fd/*; do
    [ -e "$fd" ] || [ -L "$fd" ] || continue
    target="$(readlink -- "$fd" 2>/dev/null)" || return 1
    [ "$target" != "$lock (deleted)" ] || return 1
  done
  return 0
}

# The kernel's lock table is readable evidence where fd tables are hidden
# (#796). Fail closed when it cannot be read, or when it lists a lock held on
# the lock file's filesystem, on an inode with no name under the lock's
# directory, by a process whose fd table cannot show it is another file.
polaris_lock_table_shows_no_hidden_deleted_lock() {
  local lock="$1" table identity device inode major minor directory named=""
  local held_type pid location held_major held_minor held_inode
  table="$(polaris_proc_root)/locks"
  [ -r "$table" ] || return 1
  identity="$(stat -Lc '%d %i' "$lock" 2>/dev/null)" || return 1
  read -r device inode <<<"$identity"
  # glibc's gnu_dev_major/gnu_dev_minor; /proc/locks prints both in hex.
  major=$(( ((device >> 8) & 0xfff) | ((device >> 32) & ~0xfff) ))
  minor=$(( (device & 0xff) | ((device >> 12) & ~0xff) ))
  directory="$(dirname -- "$lock")"
  while read -r _ held_type _ _ pid location _; do
    [ -n "$held_type" ] || continue
    # A waiter's row ("->") holds nothing.
    [ "$held_type" != "->" ] || continue
    IFS=: read -r held_major held_minor held_inode <<<"$location"
    case "$held_major" in ''|*[!0-9a-fA-F]*) return 1 ;; esac
    case "$held_minor" in ''|*[!0-9a-fA-F]*) return 1 ;; esac
    case "$held_inode" in ''|*[!0-9]*) return 1 ;; esac
    [ "$((16#$held_major))" = "$major" ] && [ "$((16#$held_minor))" = "$minor" ] || continue
    # The current lock's holder is the binder the non-blocking flock refuses.
    [ "$held_inode" != "$inode" ] || continue
    if [ -z "$named" ]; then
      named=$'\n'"$(find "$directory" -xdev -printf '%i\n' 2>/dev/null)"$'\n'
    fi
    case "$named" in *$'\n'"$held_inode"$'\n'*) continue ;; esac
    polaris_lock_holder_fds_name_no_deleted_lock "$pid" "$lock" || return 1
  done <"$table"
  return 0
}

# Remove one socket path if orphaned. 0 = missing/removed, 1 = live holder.
polaris_remove_orphan_socket() (
  local socket="$1" lock_bin="${POLARIS_FLOCK_BIN:-flock}" \
    socket_identity current_identity pin_identity socket_pin
  if [ ! -e "$socket" ]; then
    return 0
  fi
  # Libwayland holds this lock across bind and display lifetime. Acquire it
  # non-blocking so reclaim cannot race a compositor between lock and bind.
  [ -f "$socket.lock" ] && [ ! -L "$socket.lock" ] || return 1
  polaris_wayland_lock_has_no_deleted_holder "$socket.lock" || return 1
  exec 8<"$socket.lock" || return 1
  polaris_wayland_lock_is_stable "$socket.lock" || return 1
  "$lock_bin" -n -x 8 || return 1
  polaris_wayland_lock_is_stable "$socket.lock" || return 1
  polaris_wayland_lock_has_no_deleted_holder "$socket.lock" || return 1
  [ -e "$socket" ] || return 0
  [ ! -L "$socket" ] || return 1
  # Pin the original inode with a same-filesystem hard link. If the pathname is
  # replaced during orphan validation, the original inode cannot be recycled
  # into the replacement while this pin exists.
  socket_pin="${socket}.polaris-pin.$$.$RANDOM"
  [ ! -e "$socket_pin" ] && [ ! -L "$socket_pin" ] || return 1
  ln -- "$socket" "$socket_pin" 2>/dev/null || return 1
  trap 'rm -f -- "$socket_pin"' EXIT
  socket_identity="$(stat -Lc '%d:%i:%f' "$socket_pin" 2>/dev/null)" || return 1
  polaris_socket_is_orphan "$socket" || return 1
  polaris_wayland_lock_is_stable "$socket.lock" || return 1
  polaris_wayland_lock_has_no_deleted_holder "$socket.lock" || return 1
  current_identity="$(stat -Lc '%d:%i:%f' "$socket" 2>/dev/null)" || return 1
  pin_identity="$(stat -Lc '%d:%i:%f' "$socket_pin" 2>/dev/null)" || return 1
  [ "$pin_identity" = "$socket_identity" ] \
    && [ "$current_identity" = "$socket_identity" ] || return 1
  echo "polaris: reclaiming orphan socket $socket" >&2
  rm -f "$socket" 2>/dev/null || return 1
  [ ! -e "$socket" ] && [ ! -S "$socket" ] || return 1
  # Never unlink the lock path: a process may hold its inode while another
  # binder creates and acquires a replacement inode.
  return 0
)

# Reclaim dead gamescope-* residue after crash. Fails closed on live holders.
polaris_reclaim_orphan_gamescope_sockets() {
  local runtime_dir="$1" name socket
  for name in gamescope-0 gamescope-1 gamescope-0-ei gamescope-1-ei; do
    socket="$runtime_dir/$name"
    if [ -e "$socket" ] || [ -S "$socket" ]; then
      if ! polaris_remove_orphan_socket "$socket"; then
        echo "polaris: refusing destructive cleanup of live unowned $socket" >&2
        return 1
      fi
    fi
  done
  return 0
}

polaris_xwayland_pid() {
  local pid="$1" executable exe_path
  exe_path="$(readlink "$(polaris_proc_root)/$pid/exe" 2>/dev/null)" || return 1
  [ "${exe_path##*/}" = Xwayland ] || return 1
  IFS= read -r executable < <(tr '\0' '\n' <"$(polaris_proc_root)/$pid/cmdline" 2>/dev/null) || return 1
  [ "${executable##*/}" = Xwayland ]
}

# Xwayland ownership: PPID ancestry when still under gamescope, else the
# compositor's private session/pgid after reparent-to-systemd (common once
# Xwayland daemonizes). Never use user service cgroups — those are shared.
polaris_pid_related_to_root() {
  local pid="$1" root="$2" root_sid root_pgid
  [ "$pid" != "$root" ] || return 1
  polaris_pid_is_descendant "$pid" "$root" && return 0
  # gamescope is session leader (sid == pgid == pid). Reparented Xwayland keeps
  # that sid/pgid; require the leader still owns the private session.
  polaris_process_fields "$root" || return 1
  root_sid="$POLARIS_PROCESS_SESSION_ID"
  root_pgid="$POLARIS_PROCESS_PGID"
  [ "$root_sid" = "$root" ] && [ "$root_pgid" = "$root" ] || return 1
  polaris_process_fields "$pid" || return 1
  [ "$POLARIS_PROCESS_SESSION_ID" = "$root_sid" ] \
    && [ "$POLARIS_PROCESS_PGID" = "$root_pgid" ]
}

polaris_unique_unix_socket_inode() {
  local wanted="$1" flags state inode path selected=
  [ -r "$(polaris_proc_net_unix)" ] || return 1
  # /proc/net/unix columns: num ref protocol flags type state inode path …
  # Every connection made through the pathname adds a row carrying the
  # listener's path: queued (02, inode 0) until accepted, then connected (03).
  # Those rows are clients, not bound generations. Select the single listening
  # row (flags 00010000, state 01) and refuse a second listener or any other
  # row shape, which may be an unlink/rebind generation.
  while read -r _ _ _ flags _ state inode path _; do
    [ "$path" = "$wanted" ] || continue
    case "$inode" in ''|*[!0-9]*) return 1 ;; esac
    case "$flags:$state" in
      00000000:02|00000000:03) continue ;;
      00010000:01) ;;
      *) return 1 ;;
    esac
    [ -z "$selected" ] || return 1
    selected="$inode"
  done <"$(polaris_proc_net_unix)" || return 1
  [ -n "$selected" ] || return 1
  printf '%s\n' "$selected"
}

# Candidate enumeration is only a performance prefilter. Every returned PID is
# still authenticated below by executable/cmdline identity, exact process
# generation, private-session ancestry, and ownership of the selected socket.
polaris_xwayland_fast_candidates_available() {
  local proc_root pgrep_bin="${POLARIS_PGREP_BIN:-pgrep}"
  proc_root="$(polaris_proc_root)"
  # An explicit binary permits the production fast-path/fallback contract to be
  # exercised against a synthetic proc root. Production never trusts a custom
  # proc tree merely because the host pgrep can see unrelated real processes.
  [ "$proc_root" = /proc ] || [ -n "${POLARIS_PGREP_BIN:-}" ] || return 1
  command -v "$pgrep_bin" >/dev/null 2>&1
}

polaris_xwayland_candidates() {
  local mode="${1:-fast}" proc_root process pid exe_path pgrep_bin="${POLARIS_PGREP_BIN:-pgrep}"
  proc_root="$(polaris_proc_root)"
  case "$mode" in
    fast)
      if polaris_xwayland_fast_candidates_available; then
        {
          "$pgrep_bin" -x Xwayland 2>/dev/null || true
          # Some launchers change the short comm while retaining the exact
          # Xwayland executable/argv identity validated below.
          "$pgrep_bin" -f '(^|/)Xwayland([[:space:]]|$)' 2>/dev/null || true
        } | awk '!seen[$0]++'
        return 0
      fi
      ;;
    authoritative) ;;
    *) return 2 ;;
  esac
  # A fast snapshot can race exec/comm publication or fail independently of
  # procfs. Scan executable identities once before rejecting an otherwise live
  # compositor generation. The caller reuses this snapshot for every X socket.
  for process in "$proc_root"/[0-9]*; do
    [ -d "$process" ] || continue
    pid="${process##*/}"
    case "$pid" in ''|*[!0-9]*) continue ;; esac
    exe_path="$(readlink "$process/exe" 2>/dev/null || true)"
    [ "${exe_path##*/}" = Xwayland ] && printf '%s\n' "$pid"
  done
}

polaris_discover_xwayland_display() {
  local marker="$1" expected_role="${2:-}" xdir socket name display inode pid final_inode candidate_mode
  local best='' best_pid='' best_start='' best_inode='' best_socket='' marker_line
  local candidates=()
  polaris_validate_marker "$marker" "$expected_role" || return 1
  local root_pid="$POLARIS_MARKER_PID" root_start="$POLARIS_MARKER_START_TIME" root_executable="$POLARIS_MARKER_EXECUTABLE"
  marker_line="$(<"$marker")"
  xdir="$(polaris_x11_socket_dir)"
  for candidate_mode in fast authoritative; do
    candidates=()
    mapfile -t candidates < <(polaris_xwayland_candidates "$candidate_mode")
    for socket in "$xdir"/X*; do
      [ -e "$socket" ] || continue
      name="${socket##*/}"
      display="${name#X}"
      case "$display" in ''|*[!0-9]*) continue ;; esac
      # Duplicate pathname generations are ambiguous after unlink/rebind. The
      # process may hold an old inode while clients route to an unrelated new one.
      inode="$(polaris_unique_unix_socket_inode "$socket")" || continue
      for pid in "${candidates[@]}"; do
        case "$pid" in ''|*[!0-9]*) continue ;; esac
        [ "$pid" != "$root_pid" ] || continue
        if polaris_xwayland_pid "$pid" && polaris_pid_related_to_root "$pid" "$root_pid" \
            && polaris_pid_holds_inode "$pid" "$inode" \
            && polaris_process_fields "$pid"; then
          if [ -z "$best" ] || [ "$display" -lt "$best" ]; then
            best="$display"
            best_pid="$pid"
            best_start="$POLARIS_PROCESS_START_TIME"
            best_inode="$inode"
            best_socket="$socket"
          fi
        fi
      done
    done
    [ -z "$best" ] || break
    # When fast lookup was unavailable it already used the authoritative scan.
    # Otherwise one exact procfs fallback is required before failing closed.
    if [ "$candidate_mode" != fast ] || ! polaris_xwayland_fast_candidates_available; then
      break
    fi
  done
  [ -n "$best" ] || return 1
  # Revalidate both process generations and the exact socket ownership after
  # the scan. Numeric PIDs and procfs metadata are not stable authorizations.
  polaris_validate_process_generation "$root_pid" "$root_start" "$root_executable" || return 1
  [ -f "$marker" ] && [ "$(<"$marker")" = "$marker_line" ] || return 1
  polaris_process_fields "$best_pid" && [ "$POLARIS_PROCESS_START_TIME" = "$best_start" ] || return 1
  polaris_xwayland_pid "$best_pid" \
    && polaris_pid_related_to_root "$best_pid" "$root_pid" \
    && polaris_pid_holds_inode "$best_pid" "$best_inode" || return 1
  final_inode="$(polaris_unique_unix_socket_inode "$best_socket")" || return 1
  [ "$final_inode" = "$best_inode" ] || return 1
  printf ':%s\n' "$best"
}

polaris_write_runtime_env() (
  local marker="$1" wayland="$2" expected_role="${3:-}" runtime_dir="$4" display final_display env_tmp=''
  local lock_bin="${POLARIS_FLOCK_BIN:-flock}" marker_line role
  umask 077
  trap 'rm -f "${env_tmp:-}"' EXIT
  if [ "${POLARIS_GAMESCOPE_LOCK_HELD:-0}" != 1 ]; then
    exec 9>>"$runtime_dir/polaris-gamescope.lock" || return 1
    "$lock_bin" -x 9 || return 1
  fi
  polaris_validate_marker "$marker" "$expected_role" || return 1
  local pid="$POLARIS_MARKER_PID" start_time="$POLARIS_MARKER_START_TIME" executable_path="$POLARIS_MARKER_EXECUTABLE"
  role="$POLARIS_MARKER_ROLE"
  marker_line="$(<"$marker")"
  if [ -n "${5:-}" ] && ! polaris_idle_matches_session "$marker" "$5" "$6" "$7"; then
    return 2
  fi
  polaris_marker_owns_socket "$marker" "$runtime_dir/$wayland" "$expected_role" || return 1
  display="$(polaris_discover_xwayland_display "$marker" "$expected_role")" || return 1
  polaris_validate_process_generation "$pid" "$start_time" "$executable_path" || return 1
  [ -f "$marker" ] && [ "$(<"$marker")" = "$marker_line" ] || return 1
  # umask already 077; write env atomically then rename (no nested subshell).
  env_tmp="$runtime_dir/polaris-gamescope.env.tmp.$$"
  printf 'DISPLAY=%s\nWAYLAND_DISPLAY=%s\nGAMESCOPE_WAYLAND_DISPLAY=%s\nPOLARIS_GAMESCOPE_PID=%s\nPOLARIS_GAMESCOPE_START_TIME=%s\nPOLARIS_GAMESCOPE_ROLE=%s\nPOLARIS_GAMESCOPE_EXECUTABLE=%s\n' \
    "$display" "$wayland" "$wayland" "$pid" "$start_time" "$role" "$executable_path" >"$env_tmp" || return 1
  if [ -n "${POLARIS_RUNTIME_ENV_BEFORE_COMMIT_HOOK:-}" ]; then
    "${POLARIS_RUNTIME_ENV_BEFORE_COMMIT_HOOK}" || return 1
  fi
  # Joint publication boundary: neither selected pathname may have rebound
  # while the other was being discovered or while the temporary file was built.
  polaris_validate_process_generation "$pid" "$start_time" "$executable_path" || return 1
  [ -f "$marker" ] && [ "$(<"$marker")" = "$marker_line" ] || return 1
  polaris_marker_owns_socket "$marker" "$runtime_dir/$wayland" "$expected_role" || return 1
  final_display="$(polaris_discover_xwayland_display "$marker" "$expected_role")" || return 1
  [ "$final_display" = "$display" ] || return 1
  # Explicit status: set -e is ignored when this function is used in if/||.
  # Only clear env_tmp after a successful rename so the EXIT trap still
  # removes a leftover temp when mv fails.
  mv -f "$env_tmp" "$runtime_dir/polaris-gamescope.env" || return 1
  env_tmp=''
)

# Hjem units live under ~/.config/systemd/user (higher priority than
# mask --runtime). Mask via $XDG_RUNTIME_DIR/systemd/user.control instead.
polaris_mask_idle_unit_runtime() {
  local unit="${1:-polaris-gamescope-idle.service}"
  local rt="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
  mkdir -p "$rt/systemd/user.control"
  ln -sfn /dev/null "$rt/systemd/user.control/$unit"
  rm -f "$rt/systemd/user/$unit"
  systemctl --user daemon-reload 2>/dev/null || true
  systemctl --user stop "$unit" 2>/dev/null || true
}

polaris_unmask_idle_unit_runtime() {
  local unit="${1:-polaris-gamescope-idle.service}"
  local rt="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
  rm -f "$rt/systemd/user.control/$unit" "$rt/systemd/user/$unit"
  systemctl --user daemon-reload 2>/dev/null || true
  systemctl --user unmask --runtime "$unit" 2>/dev/null || true
}

polaris_private_session_alive() {
  local session_id="$1" proc_root process pid found=1 seen=0
  proc_root="$(polaris_proc_root)"
  [ -d "$proc_root" ] && [ -r "$proc_root" ] && [ -x "$proc_root" ] || return 2
  for process in "$proc_root"/[0-9]*; do
    [ -d "$process" ] || continue
    seen=1
    pid="${process##*/}"
    case "$pid" in ''|*[!0-9]*) continue ;; esac
    if ! polaris_read_process_stat_fields "$pid"; then
      [ ! -e "$process" ] && continue
      return 2
    fi
    [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || continue
    # Zombies cannot execute, fork, retain file descriptors, or own sockets.
    # A stopped parent may not reap them until its own terminal signal, so they
    # are terminal for teardown even while their procfs entry still exists.
    [ "$POLARIS_PROCESS_STATE" = Z ] && continue
    # Any live member of the authorized private session keeps teardown alive,
    # including descendants that moved to a separate process group.
    found=0
  done
  [ "$seen" = 1 ] || return 2
  return "$found"
}

polaris_process_group_alive() {
  local session_id="$1" process_group="$2" proc_root process pid found=1 seen=0
  proc_root="$(polaris_proc_root)"
  [ -d "$proc_root" ] && [ -r "$proc_root" ] && [ -x "$proc_root" ] || return 2
  for process in "$proc_root"/[0-9]*; do
    [ -d "$process" ] || continue
    seen=1
    pid="${process##*/}"
    case "$pid" in ''|*[!0-9]*) continue ;; esac
    if ! polaris_read_process_stat_fields "$pid"; then
      [ ! -e "$process" ] && continue
      return 2
    fi
    [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || continue
    [ "$POLARIS_PROCESS_PGID" = "$process_group" ] || continue
    [ "$POLARIS_PROCESS_STATE" = Z ] && continue
    found=0
  done
  [ "$seen" = 1 ] || return 2
  return "$found"
}

polaris_wait_process_group_stopped() {
  local session_id="$1" process_group="$2" proc_root process pid seen all_stopped
  local steps="${POLARIS_FREEZE_WAIT_STEPS:-100}"
  proc_root="$(polaris_proc_root)"
  for _ in $(seq 1 "$steps"); do
    [ -d "$proc_root" ] && [ -r "$proc_root" ] && [ -x "$proc_root" ] || return 1
    seen=0
    all_stopped=1
    for process in "$proc_root"/[0-9]*; do
      [ -d "$process" ] || continue
      pid="${process##*/}"
      case "$pid" in ''|*[!0-9]*) continue ;; esac
      if ! polaris_read_process_stat_fields "$pid"; then
        [ ! -e "$process" ] && continue
        return 1
      fi
      [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || continue
      [ "$POLARIS_PROCESS_PGID" = "$process_group" ] || continue
      seen=1
      case "$POLARIS_PROCESS_STATE" in
        T|t|Z) ;;
        *) all_stopped=0 ;;
      esac
    done
    [ "$seen" = 1 ] || return 1
    [ "$all_stopped" = 1 ] && return 0
    sleep 0.01
  done
  return 1
}

# Emergency parent-death fence for an already-proven private session. The
# surviving wrapper is the immutable authority while every other live session
# member is stopped and killed by positive PID. This deliberately avoids a
# negative-PGID signal when a sibling group has lost its leader, while still
# preventing that leaderless group from escaping after Gamescope dies.
polaris_kill_private_session_members_with_authority() {
  local session_id="$1" authority_pid="$2" authority_start="$3" authority_group="$4"
  local kill_bin="${POLARIS_KILL_BIN:-kill}" proc_root process pid index
  local target_start target_group remaining=0
  local freeze_steps="${POLARIS_FREEZE_WAIT_STEPS:-100}"
  local kill_steps="${POLARIS_KILL_WAIT_STEPS:-20}"
  local pids=() starts=() groups=()
  proc_root="$(polaris_proc_root)"
  [ -d "$proc_root" ] && [ -r "$proc_root" ] && [ -x "$proc_root" ] || return 1

  polaris_process_fields "$authority_pid" || return 1
  [ "$POLARIS_PROCESS_START_TIME" = "$authority_start" ] \
    && [ "$POLARIS_PROCESS_PGID" = "$authority_group" ] \
    && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] \
    && [ "$POLARIS_PROCESS_STATE" != Z ] || return 1

  for process in "$proc_root"/[0-9]*; do
    [ -d "$process" ] || continue
    pid="${process##*/}"
    case "$pid" in ''|*[!0-9]*) continue ;; esac
    if ! polaris_read_process_stat_fields "$pid"; then
      [ ! -e "$process" ] && continue
      return 1
    fi
    [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || continue
    [ "$pid" != "$authority_pid" ] || continue
    [ "$POLARIS_PROCESS_STATE" = Z ] && continue
    pids+=("$pid")
    starts+=("$POLARIS_PROCESS_START_TIME")
    groups+=("$POLARIS_PROCESS_PGID")
  done
  [ "${#pids[@]}" -gt 0 ] || return 0

  # Stop each exact member first. Once the captured parents are stopped they
  # cannot create more descendants; a later pass catches anything that raced
  # the enumeration before those stops committed.
  for index in "${!pids[@]}"; do
    pid="${pids[$index]}"
    target_start="${starts[$index]}"
    target_group="${groups[$index]}"
    if ! polaris_process_fields "$pid"; then
      [ ! -e "$proc_root/$pid" ] && continue
      return 1
    fi
    [ "$POLARIS_PROCESS_START_TIME" = "$target_start" ] \
      && [ "$POLARIS_PROCESS_PGID" = "$target_group" ] \
      && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || return 1
    [ "$POLARIS_PROCESS_STATE" = Z ] && continue
    if ! "$kill_bin" -STOP "$pid" 2>/dev/null; then
      [ ! -e "$proc_root/$pid" ] && continue
      return 1
    fi
    for _ in $(seq 1 "$freeze_steps"); do
      if ! polaris_process_fields "$pid"; then
        [ ! -e "$proc_root/$pid" ] && break
        return 1
      fi
      [ "$POLARIS_PROCESS_START_TIME" = "$target_start" ] \
        && [ "$POLARIS_PROCESS_PGID" = "$target_group" ] \
        && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || return 1
      case "$POLARIS_PROCESS_STATE" in
        T|t|Z) break ;;
      esac
      sleep 0.01
    done
    if polaris_process_fields "$pid"; then
      [ "$POLARIS_PROCESS_START_TIME" = "$target_start" ] \
        && [ "$POLARIS_PROCESS_PGID" = "$target_group" ] \
        && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || return 1
      case "$POLARIS_PROCESS_STATE" in
        T|t|Z) ;;
        *) return 1 ;;
      esac
    elif [ -e "$proc_root/$pid" ]; then
      return 1
    fi
  done

  # Revalidate every still-present target immediately before the destructive
  # positive-PID signal. A vanished target is already terminal; a changed
  # generation is never signalled.
  for index in "${!pids[@]}"; do
    pid="${pids[$index]}"
    target_start="${starts[$index]}"
    target_group="${groups[$index]}"
    if ! polaris_process_fields "$pid"; then
      [ ! -e "$proc_root/$pid" ] && continue
      return 1
    fi
    [ "$POLARIS_PROCESS_START_TIME" = "$target_start" ] \
      && [ "$POLARIS_PROCESS_PGID" = "$target_group" ] \
      && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || return 1
    [ "$POLARIS_PROCESS_STATE" = Z ] && continue
    case "$POLARIS_PROCESS_STATE" in T|t) ;; *) return 1 ;; esac
    if ! "$kill_bin" -KILL "$pid" 2>/dev/null; then
      [ ! -e "$proc_root/$pid" ] && continue
      return 1
    fi
  done

  for _ in $(seq 1 "$kill_steps"); do
    polaris_process_fields "$authority_pid" || return 1
    [ "$POLARIS_PROCESS_START_TIME" = "$authority_start" ] \
      && [ "$POLARIS_PROCESS_PGID" = "$authority_group" ] \
      && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] \
      && [ "$POLARIS_PROCESS_STATE" != Z ] || return 1
    remaining=0
    for process in "$proc_root"/[0-9]*; do
      [ -d "$process" ] || continue
      pid="${process##*/}"
      case "$pid" in ''|*[!0-9]*) continue ;; esac
      if ! polaris_read_process_stat_fields "$pid"; then
        [ ! -e "$process" ] && continue
        return 1
      fi
      [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || continue
      [ "$pid" != "$authority_pid" ] || continue
      [ "$POLARIS_PROCESS_STATE" = Z ] && continue
      remaining=1
    done
    [ "$remaining" = 0 ] && return 0
    sleep 0.1
  done
  return 1
}

polaris_private_session_has_no_live_siblings() {
  local session_id="$1" proc_root process pid seen=0
  proc_root="$(polaris_proc_root)"
  [ -d "$proc_root" ] && [ -r "$proc_root" ] && [ -x "$proc_root" ] || return 2
  for process in "$proc_root"/[0-9]*; do
    [ -d "$process" ] || continue
    seen=1
    pid="${process##*/}"
    case "$pid" in ''|*[!0-9]*) continue ;; esac
    if ! polaris_read_process_stat_fields "$pid"; then
      [ ! -e "$process" ] && continue
      return 2
    fi
    [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || continue
    [ "$POLARIS_PROCESS_STATE" = Z ] && continue
    [ "$POLARIS_PROCESS_PGID" = "$session_id" ] || return 1
  done
  [ "$seen" = 1 ] || return 2
  return 0
}

polaris_wait_group_leader_stopped() {
  local pid="$1" start_time="$2" session_id="$3" executable="$4"
  local steps="${POLARIS_FREEZE_WAIT_STEPS:-100}"
  for _ in $(seq 1 "$steps"); do
    if ! polaris_process_fields "$pid" \
        || [ "$POLARIS_PROCESS_START_TIME" != "$start_time" ] \
        || [ "$POLARIS_PROCESS_PGID" != "$pid" ] \
        || [ "$POLARIS_PROCESS_SESSION_ID" != "$session_id" ]; then
      return 1
    fi
    if [ -z "$executable" ]; then
      # A zombie leader still pins its PID/PGID against reuse but exposes no
      # executable. It is valid authority only while its exact generation and
      # terminal Z state remain unchanged; live group members are checked by
      # polaris_wait_process_group_stopped before any negative KILL.
      [ "$POLARIS_PROCESS_STATE" = Z ] && return 0
      return 1
    fi
    [ "$(readlink -f "$(polaris_proc_root)/$pid/exe" 2>/dev/null)" = "$executable" ] || return 1
    case "$POLARIS_PROCESS_STATE" in
      T|t) return 0 ;;
    esac
    sleep 0.01
  done
  return 1
}

polaris_wait_gamescope_stopped() {
  local pid="$1" start_time="$2" executable="$3" process_group="$4" session_id="$5"
  local steps="${POLARIS_FREEZE_WAIT_STEPS:-100}"
  for _ in $(seq 1 "$steps"); do
    if ! polaris_validate_process_generation "$pid" "$start_time" "$executable" \
        || [ "$POLARIS_PROCESS_PGID" != "$process_group" ] \
        || [ "$POLARIS_PROCESS_SESSION_ID" != "$session_id" ]; then
      return 1
    fi
    case "$POLARIS_PROCESS_STATE" in
      T|t) return 0 ;;
    esac
    sleep 0.01
  done
  return 1
}

# Kill every remaining process group of an already-authorized private session.
# Steam and pressure-vessel may move helpers into sibling groups while retaining
# the original SID. Freeze and revalidate each group leader as an immutable PGID
# reuse barrier before negative signaling. A leaderless or unreadable group
# fails closed and keeps the durable recovery claim.
polaris_kill_private_session_groups() {
  local session_id="$1" kill_bin="${POLARIS_KILL_BIN:-kill}"
  local proc_root process pid process_group group existing seen_group index
  local group_start group_executable group_rc
  local kill_steps="${POLARIS_KILL_WAIT_STEPS:-20}"
  local groups=() group_starts=() group_executables=()
  proc_root="$(polaris_proc_root)"
  [ -d "$proc_root" ] && [ -r "$proc_root" ] && [ -x "$proc_root" ] || return 1
  for process in "$proc_root"/[0-9]*; do
    [ -d "$process" ] || continue
    pid="${process##*/}"
    case "$pid" in ''|*[!0-9]*) continue ;; esac
    if ! polaris_read_process_stat_fields "$pid"; then
      [ ! -e "$process" ] && continue
      return 1
    fi
    [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || continue
    [ "$POLARIS_PROCESS_STATE" = Z ] && continue
    process_group="$POLARIS_PROCESS_PGID"
    [ "$process_group" != "$session_id" ] || continue
    seen_group=0
    for existing in "${groups[@]+"${groups[@]}"}"; do
      [ "$existing" = "$process_group" ] && seen_group=1
    done
    [ "$seen_group" = 1 ] || groups+=("$process_group")
  done
  for group in "${groups[@]+"${groups[@]}"}"; do
    polaris_process_fields "$group" || return 1
    [ "$POLARIS_PROCESS_PGID" = "$group" ] \
      && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || return 1
    group_start="$POLARIS_PROCESS_START_TIME"
    if [ "$POLARIS_PROCESS_STATE" = Z ]; then
      # An unreaped group leader is an immutable numeric PGID barrier even
      # though procfs no longer exposes its executable. A live sibling caused
      # this group to be collected; all such siblings still must freeze T/t.
      group_executable=''
    else
      group_executable="$(readlink -f "$proc_root/$group/exe" 2>/dev/null)" || return 1
      [ -n "$group_executable" ] || return 1
    fi
    group_starts+=("$group_start")
    group_executables+=("$group_executable")
  done
  for index in "${!groups[@]}"; do
    group="${groups[$index]}"
    # Freeze the entire validated group, not a positive PID. The live exact
    # group leader is the PGID-reuse barrier; the post-signal identity and
    # kernel-state checks prove that the barrier actually entered T/t.
    "$kill_bin" -STOP "-$group" 2>/dev/null || return 1
    polaris_wait_group_leader_stopped \
      "$group" "${group_starts[$index]}" "$session_id" "${group_executables[$index]}" || return 1
    polaris_wait_process_group_stopped "$session_id" "$group" || return 1
  done
  # The original group is already frozen, and every group found above is now
  # frozen. A group created during enumeration is not authorized by this pass;
  # fail with the marked compositor still alive so a retry can enumerate it.
  for process in "$proc_root"/[0-9]*; do
    [ -d "$process" ] || continue
    pid="${process##*/}"
    case "$pid" in ''|*[!0-9]*) continue ;; esac
    if ! polaris_read_process_stat_fields "$pid"; then
      [ ! -e "$process" ] && continue
      return 1
    fi
    [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || continue
    [ "$POLARIS_PROCESS_STATE" = Z ] && continue
    process_group="$POLARIS_PROCESS_PGID"
    [ "$process_group" != "$session_id" ] || continue
    seen_group=0
    for existing in "${groups[@]+"${groups[@]}"}"; do
      [ "$existing" = "$process_group" ] && seen_group=1
    done
    [ "$seen_group" = 1 ] || return 1
  done
  for index in "${!groups[@]}"; do
    group="${groups[$index]}"
    polaris_wait_group_leader_stopped \
      "$group" "${group_starts[$index]}" "$session_id" "${group_executables[$index]}" || return 1
    polaris_wait_process_group_stopped "$session_id" "$group" || return 1
    "$kill_bin" -KILL "-$group" 2>/dev/null || return 1
    for _ in $(seq 1 "$kill_steps"); do
      if polaris_process_group_alive "$session_id" "$group"; then
        sleep 0.1
        continue
      else
        group_rc=$?
        [ "$group_rc" -eq 1 ] || return 1
        break
      fi
    done
    if polaris_process_group_alive "$session_id" "$group"; then
      return 1
    else
      group_rc=$?
      [ "$group_rc" -eq 1 ] || return 1
    fi
  done
  polaris_private_session_has_no_live_siblings "$session_id"
}

# Pause only the exact marked compositor while its primary-child wrapper is
# still runnable. This closes the interval where Steam/Xwayland can disappear
# and drive Gamescope's X11 I/O abort before the full private group fence owns
# teardown. A failed pre-commit proof resumes only the same immutable process;
# success deliberately leaves it stopped for polaris_stop_marked_gamescope().
polaris_freeze_marked_gamescope() (
  local marker="$1" expected_role="$2" runtime_dir="$3"
  local kill_bin="${POLARIS_KILL_BIN:-kill}" lock_bin="${POLARIS_FLOCK_BIN:-flock}"
  local marker_line pid start_time executable_path pgid session_id
  local freeze_requested=0 freeze_committed=0
  umask 077
  if [ "${POLARIS_GAMESCOPE_LOCK_HELD:-0}" != 1 ]; then
    exec 9>>"$runtime_dir/polaris-gamescope.lock" || return 1
    "$lock_bin" -x 9 || return 1
  fi
  polaris_validate_marker "$marker" "$expected_role" || return 1
  marker_line="$(<"$marker")"
  pid="$POLARIS_MARKER_PID"
  start_time="$POLARIS_MARKER_START_TIME"
  executable_path="$POLARIS_MARKER_EXECUTABLE"
  pgid="$POLARIS_PROCESS_PGID"
  session_id="$POLARIS_PROCESS_SESSION_ID"
  [ "$pgid" -gt 1 ] 2>/dev/null && [ "$session_id" = "$pgid" ] || return 1
  polaris_process_fields "$pgid" || return 1
  [ "$POLARIS_PROCESS_PGID" = "$pgid" ] \
    && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || return 1
  [ -f "$marker" ] && [ "$(<"$marker")" = "$marker_line" ] || return 1

  trap '
    if [ "$freeze_committed" = 0 ] \
        && [ "$freeze_requested" = 1 ] \
        && polaris_validate_process_generation "$pid" "$start_time" "$executable_path" \
        && [ "$POLARIS_PROCESS_PGID" = "$pgid" ] \
        && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ]; then
      "$kill_bin" -CONT "$pid" 2>/dev/null || true
    fi
  ' EXIT
  polaris_validate_process_generation "$pid" "$start_time" "$executable_path" || return 1
  [ "$POLARIS_PROCESS_PGID" = "$pgid" ] \
    && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || return 1
  [ -f "$marker" ] && [ "$(<"$marker")" = "$marker_line" ] || return 1
  freeze_requested=1
  "$kill_bin" -STOP "$pid" 2>/dev/null || return 1
  polaris_wait_gamescope_stopped \
    "$pid" "$start_time" "$executable_path" "$pgid" "$session_id" || return 1
  [ -f "$marker" ] && [ "$(<"$marker")" = "$marker_line" ] || return 1
  freeze_committed=1
)

polaris_stop_marked_gamescope() (
  local marker="$1" expected_role="$2" runtime_dir="$3" kill_bin="${POLARIS_KILL_BIN:-kill}"
  local lock_bin="${POLARIS_FLOCK_BIN:-flock}"
  local marker_line pid start_time executable_path pgid session_id group_leader_start group_leader_executable socket inode entry current_inode
  local owned_sockets=() kill_steps="${POLARIS_KILL_WAIT_STEPS:-20}"
  local group_stop_requested=0 destructive_signal_armed=0 group_rc
  local pre_frozen="${POLARIS_GAMESCOPE_PREFROZEN:-0}"
  umask 077
  case "$pre_frozen" in 0|1) ;; *) return 1 ;; esac
  if [ "${POLARIS_GAMESCOPE_LOCK_HELD:-0}" != 1 ]; then
    exec 9>>"$runtime_dir/polaris-gamescope.lock" || return 1
    "$lock_bin" -x 9 || return 1
  fi
  polaris_validate_marker "$marker" "$expected_role" || return 1
  marker_line="$(<"$marker")"
  pid="$POLARIS_MARKER_PID"
  start_time="$POLARIS_MARKER_START_TIME"
  executable_path="$POLARIS_MARKER_EXECUTABLE"

  for socket in "$runtime_dir"/gamescope-[0-9]* "$runtime_dir"/gamescope-[0-9]*-ei; do
    [ -e "$socket" ] || [ -S "$socket" ] || continue
    if polaris_marker_owns_socket "$marker" "$socket" "$expected_role"; then
      inode="$(polaris_socket_inode "$socket")" || continue
      owned_sockets+=("$socket|$inode")
    fi
  done

  polaris_validate_process_generation "$pid" "$start_time" "$executable_path" || return 1
  pgid="$POLARIS_PROCESS_PGID"
  session_id="$POLARIS_PROCESS_SESSION_ID"
  [ "$pgid" -gt 1 ] 2>/dev/null && [ "$session_id" = "$pgid" ] || return 1
  polaris_process_fields "$pgid" || return 1
  [ "$POLARIS_PROCESS_PGID" = "$pgid" ] \
    && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || return 1
  group_leader_start="$POLARIS_PROCESS_START_TIME"
  group_leader_executable="$(readlink -f "$(polaris_proc_root)/$pgid/exe" 2>/dev/null)" || return 1
  [ -n "$group_leader_executable" ] || return 1
  [ -f "$marker" ] && [ "$(<"$marker")" = "$marker_line" ] || return 1
  polaris_validate_process_generation "$pid" "$start_time" "$executable_path" || return 1
  [ "$POLARIS_PROCESS_PGID" = "$pgid" ] \
    && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || return 1
  if [ "$pre_frozen" = 1 ]; then
    polaris_wait_gamescope_stopped \
      "$pid" "$start_time" "$executable_path" "$pgid" "$session_id" || return 1
    # The caller has already committed to retiring the primary child while the
    # exact compositor is paused. No later failure may resume that compositor
    # over a dead Xwayland connection.
    destructive_signal_armed=1
  fi
  # Freeze the complete private process group and prove that both the immutable
  # group leader and the exact marked compositor reached kernel stop state.
  # A normal call may resume an exact group if pre-commit proof fails. A
  # pre-frozen call is already committed and must remain stopped for retry.
  trap '
    if [ "$destructive_signal_armed" = 0 ] \
        && [ "$group_stop_requested" = 1 ] \
        && polaris_process_fields "$pgid" \
        && [ "$POLARIS_PROCESS_START_TIME" = "$group_leader_start" ] \
        && [ "$POLARIS_PROCESS_PGID" = "$pgid" ] \
        && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] \
        && [ "$(readlink -f "$(polaris_proc_root)/$pgid/exe" 2>/dev/null)" = "$group_leader_executable" ]; then
      "$kill_bin" -CONT "-$pgid" 2>/dev/null || true
    fi
  ' EXIT
  # Revalidate the leader immediately before the negative-PGID freeze. Keeping
  # that exact leader alive prevents the numeric process group from being
  # recycled while stop state is established.
  polaris_process_fields "$pgid" || return 1
  [ "$POLARIS_PROCESS_START_TIME" = "$group_leader_start" ] \
    && [ "$POLARIS_PROCESS_PGID" = "$pgid" ] \
    && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || return 1
  [ "$(readlink -f "$(polaris_proc_root)/$pgid/exe" 2>/dev/null)" = "$group_leader_executable" ] || return 1
  group_stop_requested=1
  "$kill_bin" -STOP "-$pgid" 2>/dev/null || return 1
  polaris_wait_group_leader_stopped "$pgid" "$group_leader_start" "$session_id" "$group_leader_executable" || return 1
  polaris_wait_gamescope_stopped "$pid" "$start_time" "$executable_path" "$pgid" "$session_id" || return 1
  polaris_wait_process_group_stopped "$session_id" "$pgid" || return 1
  [ -f "$marker" ] && [ "$(<"$marker")" = "$marker_line" ] || return 1
  # Commit before the first helper that may send SIGKILL. An interruption after
  # this assignment can never resume Gamescope over a partially removed group.
  destructive_signal_armed=1
  polaris_kill_private_session_groups "$pgid" || return 1
  # All escaped groups must be terminal while the exact original marker and
  # frozen leader still provide retry authority. Only then kill the original.
  polaris_process_fields "$pgid" || return 1
  [ "$POLARIS_PROCESS_STATE" = T ] || [ "$POLARIS_PROCESS_STATE" = t ] || return 1
  [ "$POLARIS_PROCESS_START_TIME" = "$group_leader_start" ] \
    && [ "$POLARIS_PROCESS_PGID" = "$pgid" ] \
    && [ "$POLARIS_PROCESS_SESSION_ID" = "$session_id" ] || return 1
  [ "$(readlink -f "$(polaris_proc_root)/$pgid/exe" 2>/dev/null)" = "$group_leader_executable" ] || return 1
  polaris_wait_gamescope_stopped "$pid" "$start_time" "$executable_path" "$pgid" "$session_id" || return 1
  polaris_wait_process_group_stopped "$session_id" "$pgid" || return 1
  polaris_private_session_has_no_live_siblings "$session_id" || return 1
  [ -f "$marker" ] && [ "$(<"$marker")" = "$marker_line" ] || return 1
  "$kill_bin" -KILL "-$pgid" 2>/dev/null || return 1
  for _ in $(seq 1 "$kill_steps"); do
    if polaris_private_session_alive "$pgid"; then
      sleep 0.1
      continue
    else
      group_rc=$?
      [ "$group_rc" -eq 1 ] || return 1
      break
    fi
  done
  if polaris_private_session_alive "$pgid"; then
    return 1
  else
    group_rc=$?
    [ "$group_rc" -eq 1 ] || return 1
  fi

  # Runtime state belongs to the exact marker generation, not merely the PID.
  # Missing or changed authority fails closed and leaves env/socket state alone.
  [ -f "$marker" ] && [ "$(<"$marker")" = "$marker_line" ] || return 1
  if [ -f "$runtime_dir/polaris-gamescope.env" ] \
      && grep -qx "POLARIS_GAMESCOPE_PID=$pid" "$runtime_dir/polaris-gamescope.env" \
      && grep -qx "POLARIS_GAMESCOPE_START_TIME=$start_time" "$runtime_dir/polaris-gamescope.env" \
      && grep -qxF "POLARIS_GAMESCOPE_EXECUTABLE=$executable_path" "$runtime_dir/polaris-gamescope.env"; then
    [ "$(<"$marker")" = "$marker_line" ] || return 1
    rm -f "$runtime_dir/polaris-gamescope.env"
  fi
  for entry in "${owned_sockets[@]}"; do
    [ -f "$marker" ] && [ "$(<"$marker")" = "$marker_line" ] || return 1
    socket="${entry%|*}"
    inode="${entry##*|}"
    current_inode="$(polaris_socket_inode "$socket" 2>/dev/null || true)"
    if [ -n "$current_inode" ] && [ "$current_inode" = "$inode" ]; then
      [ "$(<"$marker")" = "$marker_line" ] || return 1
      polaris_remove_orphan_socket "$socket" || return 1
    fi
  done
  [ -f "$marker" ] && [ "$(<"$marker")" = "$marker_line" ] || return 1
  rm -f "$marker"
)

# Only Polaris's own gamescope build has --pipewire-composite-cursor
# (nix/patches/gamescope/11-pipewire-composite-cursor.patch). Stock gamescope,
# SteamOS's and Fedora's among them, rejects it as an unrecognized option and
# exits before it opens a socket, so a launcher that always passed it could not
# start on the system gamescope at all. Both launchers therefore ask the exact
# binary they are about to run, and pass the flag only when its --help lists it.
#
# POLARIS_GAMESCOPE_COMPOSITE_CURSOR overrides the question. 1 forces the flag
# on without asking, for a patched build whose --help text does not list it.
# Any other value, 0 included, forces it off, for a client that draws its own
# pointer. Unset or empty asks the binary.
#
# The answer is cached per resolved path and modification time for the life of
# the calling script, so one run never asks the same binary twice. One line on
# stderr, prefixed with the caller's name, says which way it went. Returns 0
# when the caller should pass the flag.
declare -gA POLARIS_COMPOSITE_CURSOR_PROBES=()

polaris_gamescope_composite_cursor_enabled() {
  local gamescope="$1" caller="$2" path mtime key verdict help detail=""
  local help_status=0 help_limit=""
  case "${POLARIS_GAMESCOPE_COMPOSITE_CURSOR:-}" in
    '')
      ;;
    1)
      echo "$caller: composite cursor on (forced by POLARIS_GAMESCOPE_COMPOSITE_CURSOR=1)" >&2
      return 0
      ;;
    *)
      echo "$caller: composite cursor off (POLARIS_GAMESCOPE_COMPOSITE_CURSOR=$POLARIS_GAMESCOPE_COMPOSITE_CURSOR)" >&2
      return 1
      ;;
  esac

  # type -P, not command -v: a function or alias named gamescope must not stand
  # in for the file on PATH that the launcher's exec will actually run.
  path="$(type -P -- "$gamescope" 2>/dev/null)" || path=""
  case "$path" in
    */*) ;;
    *)
      echo "$caller: composite cursor off ($gamescope not found to ask)" >&2
      return 1
      ;;
  esac
  mtime="$(stat -Lc '%Y' "$path" 2>/dev/null)" || mtime=""
  key="$path:$mtime"
  verdict="${POLARIS_COMPOSITE_CURSOR_PROBES[$key]:-}"
  if [ -z "$verdict" ]; then
    # gamescope prints its usage on stderr, so read both streams. The text
    # decides, not the exit status: a build that exits non-zero after printing
    # its usage still lists what it accepts, and one that hangs is cut off and
    # counts as not listing the option.
    if command -v timeout >/dev/null 2>&1; then
      help_limit=5
      help="$(timeout -k 1 "$help_limit" "$path" --help 2>&1 </dev/null)" || help_status=$?
    else
      help="$("$path" --help 2>&1 </dev/null)" || help_status=$?
    fi
    case " $help " in
      *[[:space:]]--pipewire-composite-cursor[[:space:]]*) verdict=on ;;
      *) verdict=off ;;
    esac
    POLARIS_COMPOSITE_CURSOR_PROBES[$key]="$verdict"
    # timeout exits 124 when it stopped --help, and 137 when TERM was not enough
    # and it sent KILL a second later.
    case "$help_status:$help_limit" in
      0:*) ;;
      124:?*|137:?*) detail=", --help timed out after $help_limit s" ;;
      *) detail=", --help exited $help_status" ;;
    esac
  fi
  if [ "$verdict" = on ]; then
    echo "$caller: composite cursor on ($path lists --pipewire-composite-cursor)" >&2
    return 0
  fi
  echo "$caller: composite cursor off ($path does not list --pipewire-composite-cursor$detail; only a Polaris-patched gamescope has it, and POLARIS_GAMESCOPE_COMPOSITE_CURSOR=1 forces it for such a build whose --help omits it)" >&2
  return 1
}
