#!/bin/bash
# Builds the LumiHop Host installer. Run it in an MSYS2 UCRT64 shell, from anywhere:
#
#   lumihop/build-installer.sh 2026.1229.1 /path/to/dotnet.exe
#
# It needs the packages of docs/building.md, libtiff, Node.js and a .NET SDK.
set -euo pipefail

version=$1
dotnet=$(cygpath -m "$2")
cd "$(dirname "$0")/.."

[[ $version =~ ^20[0-9]{2}\.[0-9]{3,4}\.[0-9]+$ ]] || { echo "The version must look like 2026.1229.1"; exit 1; }
[[ -z $(git -c core.autocrlf=true status --porcelain) ]] || { echo "Commit your changes first"; exit 1; }

export PATH="$PATH:/c/Program Files/nodejs" DOTNET_ROLL_FORWARD=Major DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1
export DOTNET_ROOT; DOTNET_ROOT=$(cygpath -w "$(dirname "$dotnet")")
export BRANCH=master BUILD_VERSION="v$version" COMMIT; COMMIT=$(git rev-parse HEAD)

build=build/release
# A failed build must not leave an old installer that looks like a new one
rm -rf "$build/LumiHop-Host-x64.msi" "$build/cpack_artifacts"
# CMake installs WiX here each time, which fails if it is there already
rm -rf "$build/.wix"
cmake -B $build -G Ninja -S . -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_DOCS=OFF -DBUILD_TESTS=OFF \
  -DSUNSHINE_ASSETS_DIR=assets -DDOTNET_EXECUTABLE="$dotnet" \
  -DSUNSHINE_PUBLISHER_NAME=LumiHop \
  -DSUNSHINE_PUBLISHER_WEBSITE=https://github.com/mdrumanbadsha35-a11y/lumihop-host \
  -DSUNSHINE_PUBLISHER_ISSUE_URL=https://github.com/mdrumanbadsha35-a11y/lumihop-host/issues
cmake --build $build --parallel "${JOBS:-4}"

# Everything but system libraries must be linked into the programs
for file in $build/sunshine.exe $build/tools/sunshinesvc.exe; do
  if ldd "$file" | grep -iE '/ucrt64/|not found' | grep -vi zlib1.dll; then
    echo "$file needs a library that isn't in the installer"
    exit 1
  fi
done

(cd $build && cpack -G WIX)
cp $build/cpack_artifacts/*.msi "$build/LumiHop-Host-x64.msi"
sha256sum "$build/LumiHop-Host-x64.msi"
