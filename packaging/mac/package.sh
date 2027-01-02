#!/usr/bin/env bash
# Makes the Mac installer. usage: package.sh BUILD_DIR OUT_DIR [premiere|lightroom|captureone]
# To give it to others without a security warning, set
#   APP_SIGN="Developer ID Application: ..."  PKG_SIGN="Developer ID Installer: ..."
#   NOTARY_PROFILE=name   (made once with: xcrun notarytool store-credentials name)
set -euo pipefail
build=$(cd "$1" && pwd); mkdir -p "$2"; out=$(cd "$2" && pwd)
root=$(cd "$(dirname "$0")/../.." && pwd)
name=$(sed -n 's/^set(PRODUCT_NAME "\(.*\)")/\1/p' "$root/CMakeLists.txt")
id=$(sed -n 's/^set(PRODUCT_ID "\(.*\)")/\1/p' "$root/CMakeLists.txt")
version=$(sed -n 's/^project(.* VERSION \([0-9.]*\).*/\1/p' "$root/CMakeLists.txt")
if [ "${3:-}" = premiere ]; then
    id=$id.premiere
    bundle=$build/premiere/$name.plugin binary=Contents/MacOS/$name pkg=$out/$name-$version-Premiere-Mac.pkg
    folder="/Library/Application Support/Adobe/Common/Plug-ins/7.0/MediaCore"
    host="Premiere Pro" place="Effects, Video Effects, NVMD Corporation"
elif [ "${3:-}" = lightroom ]; then
    old=$id.photo id=$id.photo.$3
    bundle="$build/photo/$3/$name for Lightroom.app" binary=Contents/MacOS/$name pkg=$out/$name-$version-Lightroom-Mac.pkg
    folder=/Applications
    host="Lightroom Classic" place=
elif [ "${3:-}" = captureone ]; then
    old=$id.photo id=$id.photo.$3
    bundle="$build/photo/$3/$name for Capture One.app" binary=Contents/MacOS/$name pkg=$out/$name-$version-CaptureOne-Mac.pkg
    folder=/Applications
    host="Capture One" place=
else
    bundle=$build/$name.ofx.bundle binary=Contents/MacOS/$name.ofx pkg=$out/$name-$version-Mac.pkg
    folder=/Library/OFX/Plugins
    host="DaVinci Resolve" place="Effects, OpenFX"
fi
[ -f "$bundle/Contents/Resources/depth.onnx" ] || { echo "the bundle has no depth map file" >&2; exit 1; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/root"
cp -R "$bundle" "$tmp/root/"
plugin=$tmp/root/$(basename "$bundle")
strip -x "$plugin/$binary"
xattr -cr "$tmp/root"
if [ -n "${APP_SIGN:-}" ]; then
    sign=(--force --options runtime --timestamp --sign "$APP_SIGN")
    codesign "${sign[@]}" "$plugin/Contents/Resources/libonnxruntime.dylib"
    codesign "${sign[@]}" "$plugin"
else
    # No certificate: a plain signature over the whole bundle. The one the linker
    # gives covers only the program file, and Premiere 25.2 and later is reported to
    # ignore a plugin whose bundle signature does not check out.
    codesign --force --sign - "$plugin"
fi
codesign --verify --deep --strict "$plugin"
# always install to the shared folder, even when an older copy lives elsewhere
pkgbuild --analyze --root "$tmp/root" "$tmp/c.plist" >/dev/null
buddy=/usr/libexec/PlistBuddy
if $buddy -c "Print :0" "$tmp/c.plist" >/dev/null 2>&1; then
    $buddy -c "Set :0:BundleIsRelocatable false" "$tmp/c.plist" 2>/dev/null ||
        $buddy -c "Add :0:BundleIsRelocatable bool false" "$tmp/c.plist"
fi
scripts=()
found="Start $host and look for <b>$name</b> in $place."
if [ -n "${old:-}" ]; then
    mkdir "$tmp/scripts"
    # 0.2.16 had one app for both photo programs. It goes, with its line in Lightroom's menu.
    cat > "$tmp/scripts/postinstall" <<P
#!/bin/sh
who=\$(stat -f %Su /dev/console)
app="$folder/$name.app"
if [ "\$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "\$app/Contents/Info.plist" 2>/dev/null)" = "$old" ]; then
    rm -rf "\$app"
    pkgutil --forget "$old" >/dev/null 2>&1
    home=\$(dscl . -read "/Users/\$who" NFSHomeDirectory 2>/dev/null | sed 's/^NFSHomeDirectory: *//')
    entry="\$home/Library/Application Support/Adobe/Lightroom/External Editor Presets/$name.lrtemplate"
    if [ -n "\$home" ] && grep -q "\"/\$app\"" "\$entry" 2>/dev/null; then rm -f "\$entry"; fi
fi
P
    if [ "$3" = lightroom ]; then
        # puts Thorium in Lightroom's Edit In menu, for the person at the screen
        cat >> "$tmp/scripts/postinstall" <<P
[ "\$who" = root ] || launchctl asuser "\$(id -u "\$who")" sudo -H -u "\$who" "$folder/$(basename "$bundle")/$binary" --setup
P
        found="Start Lightroom Classic, right-click a photo and choose <b>Edit In, $name</b>."
    else
        found="In Capture One, right-click a photo and choose <b>Edit With, $name for Capture One</b>."
    fi
    echo "exit 0" >> "$tmp/scripts/postinstall"
    chmod 755 "$tmp/scripts/postinstall"
    scripts=(--scripts "$tmp/scripts")
fi
pkgbuild --root "$tmp/root" ${scripts[@]+"${scripts[@]}"} --component-plist "$tmp/c.plist" --identifier "$id" --version "$version" \
    --install-location "$folder" "$tmp/part.pkg"
mkdir "$tmp/pages"
cp "$root/packaging/art/background.png" "$tmp/pages/"
# dark on every Mac, also where the system itself is set to light
page() {
    cat <<H
<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="color-scheme" content="dark"><style>
html{background:#0d0b12}body{margin:0;padding:22px 24px;font:13px/1.5 -apple-system,sans-serif;color:#ece8f2}
h1{margin:0 0 6px;font-size:28px;color:#fff}hr{width:120px;height:4px;margin:0 0 18px;border:0;background:linear-gradient(90deg,#5a0d16,#d11a2e,#f07a26,#e8d6b4,#0f6a78,#0a4a55)}b{color:#f07a26}
</style></head><body><h1>$1</h1><hr><p>$2</p><p>$3</p><p><small>$4</small></p></body></html>
H
}
page "$name" "Vintage lenses, anamorphics and cinema filters for $host." "<b>Close $host first</b>, then click Continue." "Lens names only say what a look is matched to. Not affiliated with or endorsed by the lens makers." > "$tmp/pages/welcome.html"
page "$name is installed" "$found" "" "Not affiliated with or endorsed by the lens makers." > "$tmp/pages/done.html"
# the picture is for dark Macs only: on light ones the words around the page are black
cat > "$tmp/dist.xml" <<X
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
  <title>$name</title>
  <background-darkAqua file="background.png" mime-type="image/png" alignment="topleft" scaling="tofit"/>
  <welcome file="welcome.html" mime-type="text/html"/>
  <conclusion file="done.html" mime-type="text/html"/>
  <options customize="never" hostArchitectures="arm64" require-scripts="false"/>
  <volume-check><allowed-os-versions><os-version min="12.0"/></allowed-os-versions></volume-check>
  <choices-outline><line choice="main"/></choices-outline>
  <choice id="main"><pkg-ref id="$id"/></choice>
  <pkg-ref id="$id" version="$version">part.pkg</pkg-ref>
</installer-gui-script>
X
productbuild --distribution "$tmp/dist.xml" --package-path "$tmp" --resources "$tmp/pages" "$tmp/full.pkg"
# productbuild notes down who built it. Pack the same files again without that.
mkdir "$tmp/open"
(cd "$tmp/open" && xar -xf "$tmp/full.pkg" && xar --distribution --compression none -cf "$tmp/clean.pkg" *)
if xar --dump-toc=- -f "$tmp/clean.pkg" | grep -q "<user>"; then echo "the installer names its builder" >&2; exit 1; fi
if [ -n "${PKG_SIGN:-}" ]; then
    productsign --sign "$PKG_SIGN" "$tmp/clean.pkg" "$pkg"
else
    cp "$tmp/clean.pkg" "$pkg"
fi
if [ -n "${NOTARY_PROFILE:-}" ]; then
    xcrun notarytool submit "$pkg" --keychain-profile "$NOTARY_PROFILE" --wait
    xcrun stapler staple "$pkg"
fi
ls -l "$out"
