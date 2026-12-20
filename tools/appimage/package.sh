#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

root=$(cd -- "$(dirname -- "$0")/../.." && pwd)
bin=$(realpath -- "$1")
output=$(realpath -s -- "$2")
source_url=$3
tag=${4:-}
work=$(mktemp -d -- "$(dirname -- "$output")/.appimage.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT

package="$work/package"
mkdir -p "$package/licenses" "$package/_fastnation_/dlls"
cp "$root"/licenses/* "$package/licenses/"

# NVIDIA DLSS Super Resolution, pinned to the SDK release tag and checked by hash.
dlss=https://raw.githubusercontent.com/NVIDIA/DLSS/v310.9.16
while read -r hash url file; do
    curl --fail --silent --show-error --location --retry 3 "$url" --output "$package/$file"
    echo "$hash  $package/$file" | sha256sum --check --quiet
done <<EOF
30982c937afed85c96b8d313323de9a650a2eec6de1bb0f714b21750f4ce98f6 $dlss/lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.310.9.16 _fastnation_/dlls/libnvidia-ngx-dlss.so.310.9.16
d4216e39ebef5f9b50a6712ebb37beeb5379862a67733a9999c651f21592aaf0 $dlss/LICENSE.txt licenses/NVIDIA-DLSS-SDK.txt
EOF

for exe in fastnation fastnation_debug; do
    name=fastnation
    [[ "$exe" != fastnation_debug ]] || name+=' Debug'
    cat > "$work/$exe.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=$name
Exec=$exe
Icon=fastnation
Categories=Game;
EOF
    appdir="$work/$exe.AppDir"
    APPIMAGE_EXTRACT_AND_RUN=1 linuxdeploy --appdir "$appdir" --executable "$bin/$exe" \
        --desktop-file "$work/$exe.desktop" --icon-file "$root/tools/appimage/fastnation.svg" \
        --exclude-library 'libvulkan.so*'
    if [[ "$exe" == fastnation && -n "$tag" ]]; then
        [[ "$tag" =~ ^v[0-9]+(\.[0-9]+){1,2}(-(alpha|beta|rc)(\.[0-9]+)?)?$ ]]
        asset=$(basename -- "$output")
        [[ "$asset" == fastnation-Linux-x86_64.zip || "$asset" == fastnation-Linux-x86_64-AVX1.zip ]]
        mv -- "$appdir/AppRun" "$appdir/AppRun.game"
        CGO_ENABLED=0 GOOS=linux GOARCH=amd64 go build -trimpath \
            -ldflags "-s -w -X main.currentTag=$tag -X main.assetName=$asset" \
            -o "$appdir/AppRun" "$root/tools/appimage/update.go"
    fi
    ARCH=x86_64 APPIMAGE_EXTRACT_AND_RUN=1 appimagetool --no-appstream "$appdir" "$package/$exe.AppImage"
done

(
    cd "$root"
    printf '%s\n\n' "fastnation is licensed under GPL-2.0-or-later and builds on shadPS4. Source code: $source_url"
    for notice in \
        src/externals/{ffmpeg/LICENSE.md,sdl3/LICENSE.txt,sdl3/src/hidapi/LICENSE-orig.txt,imgui/LICENSE.txt,stb/LICENSE,zydis/LICENSE} \
        src/externals/{zydis/dependencies/zycore/LICENSE,xbyak/COPYRIGHT,xxhash/LICENSE,zstd/LICENSE,fmt/LICENSE} \
        src/externals/{magic_enum/LICENSE,LibAtrac9/LICENSE,fidelityfx/LICENSE.txt,fidelityfx-fsr3/LICENSE.txt} src/ui/fonts/OFL.txt licenses/OFL-Noto-CJK.txt src/present/fsr/LICENSE.txt; do
        printf '\n=== %s ===\n\n' "$notice"
        cat "$notice"
    done
    printf '\n=== Upscaler library in _fastnation_/dlls ===\n\n%s\n\n%s\n' \
        'fastnation loads this unmodified NVIDIA binary at run time when DLSS is selected. It is not part of fastnation and the GPL does not cover it.' \
        'NVIDIA DLSS Super Resolution 310.9.16 (libnvidia-ngx-dlss.so.310.9.16), from https://github.com/NVIDIA/DLSS: NVIDIA RTX SDKs license (NVIDIA-DLSS-SDK.txt).'
    printf '\n=== AppImage Type 2 runtime ===\n%s\n' 'https://github.com/AppImage/type2-runtime#license'
    if [[ -n "$tag" ]]; then
        printf '\n=== Go standard library ===\n'
        goroot=$(go env GOROOT)
        if [[ -f "$goroot/LICENSE" ]]; then cat "$goroot/LICENSE"; else cat "$goroot/src/vendor/golang.org/x/net/LICENSE"; fi
    fi
    {
        printf '%s\n' libshaderc-dev glslang-dev spirv-tools libvulkan-dev
        find "$work" -path '*/usr/lib/*.so*' -printf '%f\n' | sort -u | while read -r name; do
            { dpkg-query -S "/usr/lib/x86_64-linux-gnu/$name" 2>/dev/null || true; } | sed -n 's/: .*//p'
        done
    } | sed 's/:.*//' | sort -u | while read -r component; do
        notice="/usr/share/doc/$component/copyright"
        if [[ -f "$notice" ]]; then
            printf '\n=== %s ===\n\n' "$component"
            cat "$notice"
        fi
    done
) > "$package/licenses/THIRD-PARTY-NOTICES.txt"

cd "$package"
zip -q -r "$work/release.zip" fastnation.AppImage fastnation_debug.AppImage licenses _fastnation_
mv -fT -- "$work/release.zip" "$output"
