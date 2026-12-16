#!/bin/sh
# Cross-compiles both Windows programs with MinGW-w64 (Linux, or MSYS2 on Windows).
set -e
cd "$(dirname "$0")"; mkdir -p build bin
X=${X:-x86_64-w64-mingw32-}
C="-O2 -ffp-contract=off -Wall -Wno-misleading-indentation"
${X}gcc $C -municode -static -s -o bin/vrac.exe engine/vrac.c
${X}gcc $C -DVRAC_NO_MAIN -c -o build/vrac.o engine/vrac.c
(cd app && ${X}windres app.rc -O coff -o ../build/app.res)
P=third_party
OP="-DOPUS_BUILD -DUSE_ALLOCA -DPACKAGE_VERSION=\"1.5.2\" -I$P/opus -I$P/opus/include -I$P/opus/celt -I$P/opus/silk -I$P/opus/silk/float"
if [ ! -f build/libdecoders.a ]; then                        # unchanged third-party code: built once
  mkdir -p build/tp
  for f in $(find $P/opus -name '*.c') $P/ogg/src/*.c $P/opusfile/src/*.c $P/stb/stb_vorbis.c; do
    ${X}gcc -O2 -w $OP -I$P/ogg/include -I$P/opusfile/include -c $f -o build/tp/$(echo $f | tr / _).o
  done
  ${X}ar rcs build/libdecoders.a build/tp/*.o
fi
for f in ui main listen import; do ${X}g++ $C -std=c++17 -I$P/opus/include -I$P/ogg/include -I$P/opusfile/include -c -o build/$f.o app/$f.cpp; done
${X}g++ -municode -mwindows -static -s -Wl,--gc-sections -o bin/VracStudio.exe build/main.o build/ui.o build/listen.o build/import.o build/vrac.o build/app.res \
  build/libdecoders.a -lcomctl32 -lgdiplus -ldwmapi -luxtheme -lole32 -luuid -lshell32 -lwinmm -ladvapi32 -lmfuuid
