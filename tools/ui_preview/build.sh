#!/bin/sh
# Builds and runs the desktop screen preview. Needs g++ and a PlatformIO
# build of env:cardputer-adv first (for the M5GFX sources in .pio/libdeps).
set -e
cd "$(dirname "$0")"
ROOT=../..
G=$ROOT/.pio/libdeps/cardputer-adv/M5GFX/src
mkdir -p obj out
for f in $G/lgfx/v1/*.cpp; do
  o=obj/$(basename "$f").o
  [ -f "$o" ] || g++ -std=c++17 -O1 -DLGFX_LINUX_FB -I$G -c "$f" -o "$o" &
done
for f in $G/lgfx/utility/*.c $(find $G/lgfx/Fonts -maxdepth 2 -name "*.c"); do
  o=obj/$(basename "$f").o
  [ -f "$o" ] || gcc -O1 -I$G -c "$f" -o "$o" &
done
wait
g++ -std=c++17 -O1 -DLGFX_LINUX_FB -DUI_HOST_PREVIEW -I$G -I$ROOT/src \
  main.cpp $ROOT/src/ui.cpp $ROOT/src/odid.cpp obj/*.o -o obj/ui_preview -lpthread
./obj/ui_preview
echo "wrote $(ls out/*.ppm | wc -l) screens to $(pwd)/out"
