%{!?package_version:%global package_version 1.5.1}
%global private_prefix %{_libexecdir}/polaris/gamescope
%global _build_id_links none
%global _lto_cflags %{nil}
# The WSI library belongs to this compositor alone.
%global __provides_exclude_from ^%{private_prefix}/lib64/.*$

Name:           polaris-gamescope
Version:        %{package_version}
Release:        2%{?dist}
Summary:        Private Gamescope compositor for HDR capture in Polaris
License:        BSD-2-Clause AND BSD-3-Clause AND MIT AND MIT-Khronos-old
URL:            https://github.com/ValveSoftware/gamescope
Source0:        gamescope-polaris.tar.gz
ExclusiveArch:  x86_64

# Later GCC 16 headers use std::format symbols absent from Fedora 44's base libstdc++.
%if 0%{?fedora} == 44
BuildRequires:  gcc15 gcc15-c++
%else
BuildRequires:  gcc gcc-c++
%endif
BuildRequires:  git-core meson ninja-build cmake glslang
BuildRequires:  binutils patch python3 pkgconf-pkg-config vulkan-headers wayland-protocols-devel
BuildRequires:  pkgconfig(hwdata) pkgconfig(libavif) pkgconfig(libcap) pkgconfig(libdecor-0)
BuildRequires:  pkgconfig(libdisplay-info) pkgconfig(libdrm) pkgconfig(libeis-1.0) pkgconfig(libliftoff)
BuildRequires:  pkgconfig(libpipewire-0.3) pkgconfig(libudev) pkgconfig(luajit) pkgconfig(sdl2)
BuildRequires:  pkgconfig(vulkan) pkgconfig(wayland-scanner) pkgconfig(wayland-server) pkgconfig(wayland-client)
BuildRequires:  pkgconfig(x11-xcb) pkgconfig(xcomposite) pkgconfig(xdamage) pkgconfig(xext)
BuildRequires:  pkgconfig(xfixes) pkgconfig(xkbcommon) pkgconfig(xrender) pkgconfig(xres)
BuildRequires:  pkgconfig(xtst) pkgconfig(xxf86vm) pkgconfig(xcursor) pkgconfig(xmu) pkgconfig(xi)
BuildRequires:  pkgconfig(egl) pkgconfig(gbm) pkgconfig(glesv2) pkgconfig(lcms2) pkgconfig(libinput)
BuildRequires:  pkgconfig(libseat) pkgconfig(pixman-1) pkgconfig(xcb-errors) pkgconfig(xcb-ewmh)
BuildRequires:  pkgconfig(xcb-icccm) pkgconfig(xcb-renderutil) pkgconfig(xwayland)
Requires:       xorg-x11-server-Xwayland
# Early private beta.1 KMS RPMs owned /usr/libexec/polaris with mode 0700.
# 0.11 fixed the directory. The main RPM does not own this path.
Conflicts:      (polaris-kms >= 1.5.1~beta.1-0 with polaris-kms < 1.5.1~beta.1-0.11)

%description
A side-by-side build of Valve's Gamescope for Gamescope Stream. Polaris
selects its matching reaper, shader data and Vulkan WSI layer per session.
If you have a private 1.5.1 beta.1 KMS RPM, use release 0.11 or later so
your login can enter /usr/libexec/polaris.

%prep
%setup -q -n gamescope
while read -r patch_name; do
    patch -p1 --batch --forward < "polaris-patches/$patch_name" || exit 1
done < polaris-patches/series
grep -Fq '@out@' src/Utils/DirHelpers.cpp
grep -Fq '@gamescopereaper@' src/Utils/Process.cpp
sed -i 's|@out@|%{private_prefix}|g' src/Utils/DirHelpers.cpp
sed -i 's|@gamescopereaper@|%{private_prefix}/bin/gamescopereaper|g' src/Utils/Process.cpp
# Source0 is a Git-free snapshot. Keep the real upstream revision in --version.
revision=$(cat polaris-patches/gamescope-revision)
grep -Fq 'vcs_tag = run_command(vcs_tag_cmd, check: false).stdout().strip()' src/meson.build
sed -i "s|^vcs_tag = run_command.*$|vcs_tag = '$revision'|" src/meson.build

%build
%set_build_flags
%if 0%{?fedora} == 44
export CC=gcc-15 CXX=g++-15
%endif
meson setup build --prefix=%{private_prefix} --libdir=lib64 --buildtype=plain --wrap-mode=nodownload \
    -Denable_gamescope=true -Denable_gamescope_wsi_layer=true -Denable_tests=false \
    -Denable_openvr_support=false -Dpipewire=enabled
meson compile -C build -j4

%install
meson install -C build --no-rebuild --skip-subprojects --destdir="%{buildroot}"
# Built-in SPIR-V shaders are compiled into gamescope. Its Lua and LUT data
# are installed by Meson under share/gamescope.
licenses="%{buildroot}%{_licensedir}/%{name}"
for notice in LICENSE src/reshade/LICENSE.md thirdparty/SPIRV-Headers/LICENSE \
    src/shaders/NVIDIAImageScaling/licence.txt subprojects/glm/copying.txt subprojects/stb/LICENSE \
    subprojects/libliftoff/LICENSE subprojects/libdisplay-info/LICENSE subprojects/wlroots/LICENSE \
    subprojects/vkroots/LICENSE subprojects/vkroots/LICENSES/MIT.txt; do
    install -Dp -m0644 "$notice" "$licenses/$notice"
done
sed -n '1,/^\/\/ This file was generated/{/^\/\/ This file was generated/!p;}' thirdparty/sol/sol.hpp > "$licenses/sol2.txt"
sed -n '1,/^\/\/ ARISING FROM.*SOFTWARE\./p' src/shaders/ffx_a.h > "$licenses/FidelityFX.txt"
install -d "%{buildroot}%{_docdir}/%{name}"
cp -a polaris-patches "%{buildroot}%{_docdir}/%{name}/"

%check
ulimit -c 0
prefix="%{buildroot}%{private_prefix}"
revision=$(cat polaris-patches/gamescope-revision)
"$prefix/bin/gamescope" --version > version.log 2>&1
grep -F "$revision+polhdr2" version.log
test -x "$prefix/bin/gamescopereaper"
test -s "$prefix/share/gamescope/scripts/00-gamescope/common/util.lua"
test -s "$prefix/share/gamescope/looks/grayscale_pq.cube"
test -s "$prefix/lib64/libVkLayer_FROG_gamescope_wsi_x86_64.so"
python3 -c 'import json, sys; assert json.load(open(sys.argv[1]))["layer"]["library_path"] == "%{private_prefix}/lib64/libVkLayer_FROG_gamescope_wsi_x86_64.so"' \
    "$prefix/share/vulkan/implicit_layer.d/VkLayer_FROG_gamescope_wsi.x86_64.json"
readelf -d "$prefix/bin/gamescope" > needed.log
if grep -i openvr needed.log; then exit 1; fi

%files
%dir %{_libexecdir}/polaris
%{private_prefix}/
%license %{_licensedir}/%{name}/
%doc %{_docdir}/%{name}/
