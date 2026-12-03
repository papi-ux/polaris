%global build_timestamp %(date +"%Y%m%d")

# use sed to replace these values
%global build_version 0
%global branch 0
%global commit 0
# The AppStream release date, YYYY-MM-DD: the commit date of the source in the tarball. The tarball
# has no .git and this spec no changelog for rpmbuild to set SOURCE_DATE_EPOCH from, so left at 0
# the metainfo is dated 1990-01-01, with a CMake warning (cmake/prep/release_date.cmake).
%global release_date 0

%undefine _hardened_build

Name: Polaris
Version: %{build_version}
Release: 1%{?dist}
Summary: Self-hosted game stream host for Moonlight.
License: GPLv3-only
URL: https://github.com/papi-ux/polaris
Source0: tarball.tar.gz

BuildRequires: appstream
BuildRequires: boost-devel
BuildRequires: cmake >= 3.25.0
BuildRequires: desktop-file-utils
BuildRequires: libappstream-glib
BuildRequires: libayatana-appindicator3-devel
BuildRequires: libcap-devel
BuildRequires: libcurl-devel
BuildRequires: libdrm-devel
BuildRequires: libei-devel
BuildRequires: libevdev-devel
BuildRequires: libgudev
BuildRequires: libnotify-devel
BuildRequires: libva-devel
BuildRequires: libX11-devel
BuildRequires: libxcb-devel
BuildRequires: libXcursor-devel
BuildRequires: libXfixes-devel
BuildRequires: libXi-devel
BuildRequires: libXinerama-devel
BuildRequires: libXrandr-devel
BuildRequires: libXtst-devel
BuildRequires: git
BuildRequires: glslc
BuildRequires: golang
BuildRequires: mesa-libGL-devel
BuildRequires: mesa-libgbm-devel
BuildRequires: miniupnpc-devel
BuildRequires: ninja-build
BuildRequires: nlohmann-json-devel
BuildRequires: npm
BuildRequires: numactl-devel
BuildRequires: openssl-devel
BuildRequires: opus-devel
BuildRequires: pipewire-devel
BuildRequires: pulseaudio-libs-devel
BuildRequires: python3
BuildRequires: rpm-build
BuildRequires: systemd-udev
BuildRequires: systemd-rpm-macros
BuildRequires: vulkan-loader-devel
%{?sysusers_requires_compat}
BuildRequires: wget
BuildRequires: which

# for unit tests
BuildRequires: xorg-x11-server-Xvfb

# Conditional BuildRequires for cuda-gcc based on Fedora version
%if 0%{?fedora} <= 41
BuildRequires: gcc13
BuildRequires: gcc13-c++
%global cc_binary gcc-13
%global cxx_binary g++-13
%global boost_use_static ON
%global cuda_version 13.2.1
%global cuda_build 595.58.03
%elif 0%{?fedora} <= 43
BuildRequires: gcc14
BuildRequires: gcc14-c++
%global cc_binary gcc-14
%global cxx_binary g++-14
%global boost_use_static ON
%global cuda_version 13.2.1
%global cuda_build 595.58.03
%elif 0%{?fedora} <= 45
BuildRequires: gcc15
BuildRequires: gcc15-c++
%global cc_binary gcc-15
%global cxx_binary g++-15
%global boost_use_static OFF
%global cuda_version 13.2.1
%global cuda_build 595.58.03
%else
BuildRequires: gcc
BuildRequires: gcc-c++
%global cc_binary gcc
%global cxx_binary g++
%global boost_use_static OFF
%global cuda_version %{nil}
%global cuda_build %{nil}
%endif

%global cuda_dir %{_builddir}/cuda

Requires: python3
Requires: labwc
Requires: grim
Requires: libayatana-appindicator3 >= 0.5.3
Requires: libcap >= 2.22
Requires: libcurl >= 7.0
Requires: libdrm > 2.4.97
Requires: libei >= 1.0
Requires: libevdev >= 1.5.6
Requires: libopusenc >= 0.2.1
Requires: libva >= 2.14.0
Requires: libwayland-client >= 1.20.0
Requires: libX11 >= 1.7.3.1
Requires: miniupnpc >= 2.2.4
Requires: numactl-libs >= 2.0.14
Requires: openssl >= 3.0.2
Requires: pulseaudio-libs >= 10.0
Requires: which >= 2.21
Requires: wlr-randr
Requires: xdpyinfo
Requires: xorg-x11-server-Xwayland

%description
Self-hosted game stream host for Moonlight.

%prep
# extract tarball to current directory
mkdir -p %{_builddir}/Polaris
tar -xzf %{SOURCE0} -C %{_builddir}/Polaris

# list directory
ls -a %{_builddir}/Polaris

%build
# exit on error
set -e

# Detect the architecture and Fedora version
architecture=$(uname -m)

cuda_supported_architectures=("x86_64" "aarch64")

# prepare CMAKE args
cmake_args=(
  "-B=%{_builddir}/Polaris/build"
  "-G=Ninja"
  "-S=."
  "-DBUILD_DOCS=OFF"
  "-DBUILD_WERROR=ON"
  "-DCMAKE_BUILD_TYPE=Release"
  "-DBOOST_USE_STATIC=%{boost_use_static}"
  "-DCMAKE_INSTALL_PREFIX=%{_prefix}"
  "-DPOLARIS_ASSETS_DIR=%{_datadir}/polaris"
  "-DPOLARIS_EXECUTABLE_PATH=%{_bindir}/polaris"
  "-DPOLARIS_ENABLE_WAYLAND=ON"
  "-DPOLARIS_ENABLE_X11=ON"
  "-DPOLARIS_ENABLE_DRM=ON"
  "-DPOLARIS_ENABLE_BROWSER_STREAM=ON"
  "-DPOLARIS_ENABLE_PIPEWIRE=OFF"
  "-DPOLARIS_ENABLE_PORTAL=ON"
  "-DPOLARIS_PUBLISHER_NAME=papi"
  "-DPOLARIS_PUBLISHER_WEBSITE=https://github.com/papi-ux/polaris"
  "-DPOLARIS_PUBLISHER_ISSUE_URL=https://github.com/papi-ux/polaris/issues"
)

export CC=%{cc_binary}
export CXX=%{cxx_binary}

function install_cuda() {
  # check if we need to install cuda
  if [ -f "%{cuda_dir}/bin/nvcc" ]; then
    echo "cuda already installed"
    return
  fi

  local cuda_prefix="https://developer.download.nvidia.com/compute/cuda/"
  local cuda_suffix=""
  if [ "$architecture" == "aarch64" ]; then
    local cuda_suffix="_sbsa"
  fi

  local url="${cuda_prefix}%{cuda_version}/local_installers/cuda_%{cuda_version}_%{cuda_build}_linux${cuda_suffix}.run"
  echo "cuda url: ${url}"
  wget \
    "$url" \
    --progress=bar:force:noscroll \
    --retry-connrefused \
    --tries=3 \
    -q -O "%{_builddir}/cuda.run"
  chmod a+x "%{_builddir}/cuda.run"
  "%{_builddir}/cuda.run" \
    --no-drm \
    --no-man-page \
    --no-opengl-libs \
    --override \
    --silent \
    --toolkit \
    --toolkitpath="%{cuda_dir}"
  rm "%{_builddir}/cuda.run"

  # we need to patch math_functions.h on fedora 42
  # see https://forums.developer.nvidia.com/t/error-exception-specification-is-incompatible-for-cospi-sinpi-cospif-sinpif-with-glibc-2-41/323591/3
  if [ "%{?fedora}" -eq 42 ]; then
    local math_header
    math_header="$(find "%{cuda_dir}" -path '*/include/crt/math_functions.h' -print -quit)"
    if [ -z "${math_header}" ]; then
      echo "CUDA math_functions.h was not found" >&2
      exit 1
    fi
    python3 - "${math_header}" <<'PY'
from pathlib import Path
import re
import sys

path = Path(sys.argv[1])
text = path.read_text()
if "__NV_IEC_60559_FUNCS_EXCEPTION_SPECIFIER" in text:
    print(f"{path} already has NVIDIA IEC 60559 exception specifiers")
else:
    replacements = {
        r"(sinpi\([^)]*\))(?: noexcept(?: ?\(true\))?)?;": r"\1 noexcept(true);",
        r"(sinpif\([^)]*\))(?: noexcept(?: ?\(true\))?)?;": r"\1 noexcept(true);",
        r"(cospi\([^)]*\))(?: noexcept(?: ?\(true\))?)?;": r"\1 noexcept(true);",
        r"(cospif\([^)]*\))(?: noexcept(?: ?\(true\))?)?;": r"\1 noexcept(true);",
    }
    for pattern, replacement in replacements.items():
        text, count = re.subn(pattern, replacement, text, count=1)
        if count == 0:
            raise SystemExit(f"expected CUDA declaration not found: {pattern}")
    path.write_text(text)
    print(f"Patched {path}")
PY
  fi
}

if [ -n "%{cuda_version}" ] && [[ " ${cuda_supported_architectures[@]} " =~ " ${architecture} " ]]; then
  install_cuda
  cmake_args+=("-DPOLARIS_ENABLE_CUDA=ON")
  cmake_args+=("-DCMAKE_CUDA_COMPILER:PATH=%{cuda_dir}/bin/nvcc")
  cmake_args+=("-DCMAKE_CUDA_HOST_COMPILER=%{cxx_binary}")
else
  cmake_args+=("-DPOLARIS_ENABLE_CUDA=OFF")
fi

# setup the version
export BRANCH=%{branch}
export BUILD_VERSION=v%{build_version}
export COMMIT=%{commit}
if [ "%{release_date}" != 0 ]; then
  export POLARIS_RELEASE_DATE=%{release_date}
fi

# cmake
cd %{_builddir}/Polaris
echo "cmake args:"
echo "${cmake_args[@]}"
cmake "${cmake_args[@]}"
cmake --build "%{_builddir}/Polaris/build" --parallel $(nproc)

%check
# validate the metainfo file
# appstreamcli treats the legacy hyphenated app ID as a fatal warning.
appstream-util validate %{buildroot}%{_metainfodir}/*.metainfo.xml
desktop-file-validate %{buildroot}%{_datadir}/applications/*.desktop

# run tests
cd %{_builddir}/Polaris/build
xvfb-run ./tests/test_polaris

%install
DESTDIR=%{buildroot} cmake --install %{_builddir}/Polaris/build
python3 %{_builddir}/Polaris/scripts/spaces/verify_package.py %{buildroot}

%post
echo "Polaris host integration is now explicit instead of automatic."
echo "Run after install if you want virtual input and controller support:"
echo "  sudo -H polaris --setup-host"
echo "Only add KMS capability if you plan to use DRM/KMS capture:"
echo "  sudo -H polaris --setup-host --enable-kms"
echo "Optional background autostart:"
echo "  systemctl --user enable --now polaris"

%files
# Notices for the third-party material in the bundled launcher art
%license %{_datadir}/licenses/polaris/THIRD-PARTY-NOTICES
%doc %{_docdir}/polaris/THIRD-PARTY-NOTICES

# Executables
%{_bindir}/polaris
%{_bindir}/polaris-*

# Systemd unit file for user services
%{_userunitdir}/polaris.service

# Desktop entries
%{_datadir}/applications/*.desktop

# Icons
%{_datadir}/icons/hicolor/scalable/apps/polaris.svg
%{_datadir}/icons/hicolor/scalable/status/polaris*.svg

# Metainfo
%{_datadir}/metainfo/*.metainfo.xml

# polkit actions for host setup from the Spaces page
%{_datadir}/polkit-1/actions/dev.polaris-stream.app.Polaris.policy

# Assets
%{_datadir}/polaris/**

%changelog
