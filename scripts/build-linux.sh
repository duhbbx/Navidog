#!/usr/bin/env bash
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
target="${1:?Usage: build-linux.sh ubuntu|debian|debian12|archlinux|fedora|rocky9|uos|kylin}"
. /etc/os-release
rpm_distro=""
case "$target:$ID" in
  ubuntu:ubuntu|debian:debian|debian12:debian) generator=DEB ;;
  archlinux:arch) generator=ARCH ;;
  fedora:fedora) generator=RPM; rpm_distro=Fedora ;;
  rocky9:rocky) generator=RPM; rpm_distro=RockyLinux ;;
  uos:uos|uos:uniontech|kylin:kylin|kylin:kylinlinux|kylin:openkylin|kylin:neokylin)
    if command -v dpkg-shlibdeps >/dev/null; then generator=DEB
    elif command -v rpmbuild >/dev/null; then generator=RPM
    else echo 'Install dpkg-dev or the RPM build tools on the target runner.' >&2; exit 2
    fi ;;

  *) echo "The $target build must run on its target distribution (found $ID)." >&2; exit 2 ;;
esac
shift
version_tag="${VERSION_ID:-rolling}"
arch="$(uname -m)"
build_dir="${QUESAIL_BUILD_DIR:-$root/build-$target}"
package_dir="${QUESAIL_PACKAGE_DIR:-$root/dist/$target}"
mkdir -p "$package_dir"
cmake -S "$root" -B "$build_dir" -G Ninja -DCMAKE_BUILD_TYPE=Release "$@"
cmake --build "$build_dir" --parallel "${QUESAIL_JOBS:-4}"
QT_QPA_PLATFORM=offscreen "$build_dir/quesail" --version
QT_QPA_PLATFORM=offscreen ctest --test-dir "$build_dir" --parallel "${QUESAIL_JOBS:-4}" --output-on-failure
version="$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build_dir/CMakeCache.txt")"
if [[ "$target" == ubuntu && "$arch" == x86_64 ]]; then
  python3 "$root/scripts/package-driver-components.py" "$build_dir" "$package_dir" linux-x86_64
fi
label="$version-${target%12}-$version_tag-$arch"
if [[ "${QUESAIL_RELEASE_BUILD:-false}" == true ]]; then
  case "$target" in
    uos) family=UOS ;;
    kylin) family=Kylin ;;
    *) echo "Unsupported vendor release target: $target" >&2; exit 2 ;;
  esac
  [[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ && "$version_tag" =~ ^[[:alnum:]._-]+$ && "$arch" =~ ^[[:alnum:]_]+$ ]]
  label="$version-$family-$ID-$version_tag-$arch"
fi
python3 "$root/scripts/package-linux.py" portable "$build_dir" "$package_dir" "$label"
if [[ "${QUESAIL_RELEASE_BUILD:-false}" == true ]]; then
  case "$generator" in
    DEB) extension=deb; name_var=CPACK_DEBIAN_FILE_NAME ;;
    RPM) extension=rpm; name_var=CPACK_RPM_FILE_NAME ;;
  esac
  installer="Quesail-$label.$extension"
  cpack --config "$build_dir/CPackConfig.cmake" -G "$generator" -B "$package_dir" \
    -D "$name_var=$installer"
  test -s "$package_dir/$installer"
  if [[ "$generator" == DEB ]]; then
    [[ "$(dpkg-deb -f "$package_dir/$installer" Version)" == "$version" ]]
  else
    [[ "$(rpm -qp --queryformat '%{VERSION}' "$package_dir/$installer")" == "$version" ]]
  fi
elif [[ "$generator" == ARCH ]]; then
  python3 "$root/scripts/package-linux.py" arch "$build_dir" "$package_dir" "$version"
elif [[ -n "$rpm_distro" ]]; then
  installer="Quesail-$version-$rpm_distro-$version_tag-$arch.rpm"
  cpack --config "$build_dir/CPackConfig.cmake" -G RPM -B "$package_dir" \
    -D "CPACK_RPM_FILE_NAME=$installer" \
    -D "CPACK_RPM_PACKAGE_REQUIRES=qt6-qtbase-gui"
  [[ "$(rpm -qp --queryformat '%{VERSION} %{ARCH}' "$package_dir/$installer")" == "$version $arch" ]]
else
  cpack --config "$build_dir/CPackConfig.cmake" -G "$generator" -B "$package_dir" \
    -D "CPACK_SYSTEM_NAME=$target-$version_tag-$arch"
fi
