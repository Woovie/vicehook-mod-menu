#!/bin/sh
# Builds the harness (a stand-in ViceHook.dll with ViceHook's own overlay code, and host.exe) and the
# example plugin into build/harness. Needs ViceHook's sources:
#   MSVC_SDK=/path/to/sysroot VICEHOOK_SRC=/path/to/vicehook ./tools/harness/build.sh
set -eu
cd "$(dirname "$0")/../.."
: "${MSVC_SDK:?set MSVC_SDK}" "${VICEHOOK_SRC:?set VICEHOOK_SRC to ViceHook's source tree}"
o=build/harness
mkdir -p $o
cl() { clang-cl /nologo /winsysroot "$MSVC_SDK" --target=x86_64-pc-windows-msvc /std:c++17 /O2 /MT /EHsc /W3 \
  /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_CRT_SECURE_NO_WARNINGS "$@"; }
link() { lld-link /nologo /winsysroot:"$MSVC_SDK" /machine:x64 "$@"; }
cl /I"$VICEHOOK_SRC/src" /c tools/harness/fake_vicehook.cpp /Fo$o/fake_vicehook.obj
link /dll /out:$o/ViceHook.dll $o/fake_vicehook.obj kernel32.lib user32.lib gdi32.lib ole32.lib
cl /c tools/harness/host.cpp /Fo$o/host.obj
link /out:$o/host.exe $o/host.obj kernel32.lib
mkdir -p build
llvm-lib /nologo /machine:x64 /def:sdk/vicehook/ViceHook.def /out:build/ViceHook.lib
cl /W4 /Isdk /Isdk/vicehook/inc /c examples/hello_tab.cpp /Fo$o/hello_tab.obj
link /dll /out:build/HelloTab.asi $o/hello_tab.obj build/ViceHook.lib kernel32.lib
echo "built: $o/ViceHook.dll $o/host.exe build/HelloTab.asi"
