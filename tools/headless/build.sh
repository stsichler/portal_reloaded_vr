#!/usr/bin/env bash
# Builds the mod (d3d9.dll, MSBuild) and the headless OpenVR runtime (openvr_api.dll) on Linux
# with MSVC under Wine (msvc-wine). Usage: tools/headless/build.sh [Configuration]
# (default RelWithDebInfo). Environment: MSVC (default ~/opt/msvc, the msvc-wine install),
# WINEPREFIX (default ~/opt/wineprefix-msvc).
set -euo pipefail

CONFIG=${1:-RelWithDebInfo}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
MSVC=${MSVC:-/home/stefan/opt/msvc}
export WINEPREFIX=${WINEPREFIX:-/home/stefan/opt/wineprefix-msvc}
export WINEDEBUG=-all
BIN=$MSVC/bin/x86

# msvc-wine's msbuild wrapper sets the VS 18 variables only; the project uses VS 17 (v143).
. "$BIN/msvcenv.sh"
export VCInstallDir_170="${MSVCBASE}\\" VCToolsInstallDir_170="${MSVCDIR}\\"

cd "$ROOT"
# No /m: MSBuild's worker nodes end the build silently under Wine. Output into a file, not a pipe:
# mspdbsrv.exe, started by the compiler, keeps a pipe open for 10 minutes after the build.
mkdir -p "$CONFIG"
"$BIN/msbuild" l4d2vr.sln /nologo /v:minimal /p:Configuration="$CONFIG" /p:Platform=x86 \
    /p:PostBuildEventUseInBuild=false >"$CONFIG/msbuild.log" 2>&1 || true
grep -E ' error |error MSB|-> ' "$CONFIG/msbuild.log" || true
test -f "$CONFIG/d3d9.dll" -a "$CONFIG/d3d9.dll" -nt L4D2VR/vr.cpp || { echo "d3d9.dll not built"; exit 1; }

OUT=$CONFIG/headless
mkdir -p "$OUT"
rm -f "$OUT/openvr_api.dll"
"$BIN/cl" /nologo /EHsc /O2 /MT /std:c++17 /W3 /LD /D_CRT_SECURE_NO_WARNINGS \
    /I thirdparty/openvr/include /I dxvk/include \
    tools/headless/openvr_headless/openvr_headless.cpp ws2_32.lib \
    /Fo"$OUT/" /Fe"$OUT/openvr_api.dll" | grep -v -E '^openvr_headless.cpp$|Creating library' || true
test -f "$OUT/openvr_api.dll"
echo "built $CONFIG/d3d9.dll and $OUT/openvr_api.dll"
