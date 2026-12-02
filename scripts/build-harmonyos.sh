#!/usr/bin/env bash
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
if [[ "${1:-}" == --gui ]]; then
  : "${NAVIDOG_OHOS_QT_ROOT:?Set NAVIDOG_OHOS_QT_ROOT to the Qt for HarmonyOS 6.12 prefix}"
  : "${NAVIDOG_SQLITE_SOURCE:?Set NAVIDOG_SQLITE_SOURCE to an SQLite amalgamation}"
  : "${NAVIDOG_OHOS_OPENSSL_ROOT:?Set NAVIDOG_OHOS_OPENSSL_ROOT to the HarmonyOS static OpenSSL prefix}"
  build_dir="${NAVIDOG_BUILD_DIR:-$root/build-harmonyos-gui}"
  package_dir="${NAVIDOG_PACKAGE_DIR:-$root/dist/harmonyos}"
  "$NAVIDOG_OHOS_QT_ROOT/bin/qt-cmake" -S "$root" -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DNAVIDOG_HARMONYOS=ON -DBUILD_TESTING=OFF \
    -DNAVIDOG_SQLITE_SOURCE="$NAVIDOG_SQLITE_SOURCE" \
    -DOPENSSL_ROOT_DIR="$NAVIDOG_OHOS_OPENSSL_ROOT" -DOPENSSL_USE_STATIC_LIBS=TRUE \
    -DNAVIDOG_WITH_POSTGRES=OFF -DNAVIDOG_WITH_MYSQL=OFF \
    -DNAVIDOG_WITH_ORACLE=OFF -DNAVIDOG_WITH_SQLSERVER=OFF
  release="${NAVIDOG_RELEASE_BUILD:-false}"
  hap_dir="$build_dir"
  if [[ "$release" == true ]]; then
    : "${NAVIDOG_OHOS_DEPLOY_TOOL:?Set NAVIDOG_OHOS_DEPLOY_TOOL to the Qt host harmonydeployqt executable}"
    for field in QT_HARMONYOS_SIGNING_CERT_PATH QT_HARMONYOS_SIGNING_PROFILE QT_HARMONYOS_SIGNING_STORE_FILE QT_HARMONYOS_SIGNING_KEY_ALIAS; do
      [[ -n "${!field:-}" ]] || { echo "HarmonyOS Release needs $field." >&2; exit 2; }
    done
    cmake --build "$build_dir" --target navidog --parallel "${NAVIDOG_JOBS:-4}"
    hap_dir="$(mktemp -d "$build_dir/navidog-hap.XXXXXX")"
    trap 'rm -rf -- "$hap_dir"' EXIT
    "$NAVIDOG_OHOS_DEPLOY_TOOL" --release \
      --input "$build_dir/navidog-harmony-deployment-settings.json" --output "$hap_dir"
  else
    cmake --build "$build_dir" --target navidog_make_hap --parallel "${NAVIDOG_JOBS:-4}"
  fi
  version="$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build_dir/CMakeCache.txt")"
  [[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
  mkdir -p "$package_dir"
  python3 - "$hap_dir" "$package_dir" "$version" "$release" <<'PYTHON'
import json
from pathlib import Path
from shutil import copy2
from sys import argv
from zipfile import ZipFile

directory, destination, version, release = argv[1:]
files = list(Path(directory).rglob("*.hap"))
signed = [path for path in files if path.stem.endswith("-signed") and not path.stem.endswith("-unsigned")]
candidates = signed if signed or release == "true" else files
if len(candidates) != 1:
    kind = "signed " if release == "true" else ""
    raise SystemExit(f"Expected a single {kind}Navidog HAP, found {len(candidates)} in {directory}")
filename = "Navidog-HarmonyOS.hap"
if release == "true":
    with ZipFile(candidates[0]) as archive:
        app = json.loads(archive.read("module.json"))["app"]
        if (app.get("bundleName") != "app.navidog.database"
                or app.get("versionName") != version or app.get("debug", False)):
            raise SystemExit("HAP bundle, version or build mode is not valid for Release")
    filename = f"Navidog-{version}-HarmonyOS-arm64-v8a.hap"
copy2(candidates[0], Path(destination) / filename)
PYTHON
  exit 0
fi

: "${NAVIDOG_OHOS_NATIVE:?Set NAVIDOG_OHOS_NATIVE to the HarmonyOS SDK native directory}"
toolchain="$NAVIDOG_OHOS_NATIVE/build/cmake/ohos.toolchain.cmake"
arch="${1:-arm64-v8a}"
case "$arch" in arm64-v8a|x86_64) ;; *) echo "Unsupported HarmonyOS architecture: $arch" >&2; exit 2 ;; esac
build_dir="${NAVIDOG_BUILD_DIR:-$root/build-harmonyos-$arch}"
package_dir="${NAVIDOG_PACKAGE_DIR:-$root/dist/harmonyos}"
if [[ ! -f "$toolchain" ]]; then
  echo "HarmonyOS NDK CMake toolchain not found at $toolchain" >&2
  exit 1
fi
cmake -S "$root" -B "$build_dir" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DOHOS_ARCH="$arch" -DOHOS_STL=c++_static \
  -DCMAKE_BUILD_TYPE=Release -DNAVIDOG_COMPILER_ONLY=ON -DBUILD_TESTING=OFF
cmake --build "$build_dir" --target navidog-sql --parallel "${NAVIDOG_JOBS:-4}"
mkdir -p "$package_dir"
label="Navidog-SQL-HarmonyOS-$arch"
if [[ "${NAVIDOG_RELEASE_BUILD:-false}" == true ]]; then
  version="$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build_dir/CMakeCache.txt")"
  [[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
  label="Navidog-$version-HarmonyOS-SQL-$arch"
fi
tar -czf "$package_dir/$label.tar.gz" -C "$build_dir/bin" navidog-sql
