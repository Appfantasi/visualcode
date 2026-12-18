#!/usr/bin/env bash

set -euo pipefail

interception_dir=/tmp/veyon-interception
interception_revision=39eecbbc46a52e0402f783b872ef62b0254a896a
build_dir=/tmp/veyon-build

git clone --no-checkout https://github.com/oblitum/Interception.git "$interception_dir"
git -C "$interception_dir" fetch --depth 1 origin "$interception_revision"
git -C "$interception_dir" checkout --detach FETCH_HEAD

gcc -DINTERCEPTION_EXPORT \
	-I"$interception_dir/library" \
	-shared "$interception_dir/library/interception.c" \
	-o "$MINGW_PREFIX/bin/interception.dll" \
	-Wl,--out-implib,"$MINGW_PREFIX/lib/libinterception.dll.a"
cp "$interception_dir/library/interception.h" "$MINGW_PREFIX/include/"

cp "$interception_dir/README.md" 3rdparty/interception/Interception-README.md
cp "$interception_dir/licenses/non-commercial-usage/LGPL 3.0.txt" \
	3rdparty/interception/Interception-LGPL-3.0.txt

lupdate -version
lrelease -version

cmake -S . -B "$build_dir" -G "MSYS Makefiles" \
	-DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_SYSTEM_PROCESSOR=x86_64 \
	-DCMAKE_C_FLAGS=-Wno-error=old-style-definition \
	-DCMAKE_CXX_FLAGS=-Wno-error=unused-but-set-variable \
	-DMINGW_PREFIX="$MINGW_PREFIX" \
	-DMINGW_TARGET=x86_64-w64-mingw32 \
	-DWITH_BUNDLED_LIBVNC=ON \
	-DWITH_LTO=OFF \
	-DQT_TRANSLATIONS_DIR="$MINGW_PREFIX/share/qt6/translations"

cmake --build "$build_dir" --target create-windows-installer --parallel 2
mv "$build_dir"/veyon-*setup.exe .
