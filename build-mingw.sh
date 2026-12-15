#!/bin/sh
# Cross-compiles both Windows programs with MinGW-w64 (Linux, or MSYS2 on Windows).
set -e
cd "$(dirname "$0")"; mkdir -p build bin
X=${X:-x86_64-w64-mingw32-}
C="-O2 -ffp-contract=off -Wall -Wno-misleading-indentation"
${X}gcc $C -municode -static -s -o bin/vrac.exe engine/vrac.c
${X}gcc $C -DVRAC_NO_MAIN -c -o build/vrac.o engine/vrac.c
(cd app && ${X}windres app.rc -O coff -o ../build/app.res)
for f in ui main listen; do ${X}g++ $C -std=c++17 -c -o build/$f.o app/$f.cpp; done
${X}g++ -municode -mwindows -static -s -o bin/VracStudio.exe build/main.o build/ui.o build/listen.o build/vrac.o build/app.res \
  -lcomctl32 -lgdiplus -ldwmapi -luxtheme -lole32 -luuid -lshell32 -lwinmm -ladvapi32
