#!/bin/sh
# Builds build/VHMM.asi on Linux with clang-cl and lld-link against an MSVC/Windows SDK sysroot laid out
# for /winsysroot (xwin splat --use-winsysroot-style --preserve-ms-arch-notation).
#   MSVC_SDK=/path/to/sysroot ./build.sh
# On Windows use build.bat.
set -eu
cd "$(dirname "$0")"
: "${MSVC_SDK:?set MSVC_SDK to an MSVC/Windows SDK sysroot}"
mkdir -p build
llvm-lib /nologo /machine:x64 /def:sdk/vicehook/ViceHook.def /out:build/ViceHook.lib
clang-cl /nologo /winsysroot "$MSVC_SDK" --target=x86_64-pc-windows-msvc /std:c++17 /O2 /MT /EHsc /W4 \
  /DNOMINMAX /DWIN32_LEAN_AND_MEAN /Isdk /Isdk/vicehook/inc /c src/vhmm.cpp /Fobuild/vhmm.obj
lld-link /nologo /winsysroot:"$MSVC_SDK" /machine:x64 /dll /out:build/VHMM.asi \
  build/vhmm.obj build/ViceHook.lib kernel32.lib user32.lib
echo "built: build/VHMM.asi"
