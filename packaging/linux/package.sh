#!/usr/bin/env bash
# Makes the RPM for Rocky Linux, the package for Arch Linux and CachyOS, and a
# self-installing file for other systems. All three hold the same plugin.
# usage: package.sh BUILD_DIR OUT_DIR
set -euo pipefail
build=$(cd "$1" && pwd); mkdir -p "$2"; out=$(cd "$2" && pwd)
root=$(cd "$(dirname "$0")/../.." && pwd)
name=$(sed -n 's/^set(PRODUCT_NAME "\(.*\)")/\1/p' "$root/CMakeLists.txt")
maker=$(sed -n 's/^set(PRODUCT_MAKER "\(.*\)")/\1/p' "$root/CMakeLists.txt")
version=$(sed -n 's/^project(.* VERSION \([0-9.]*\).*/\1/p' "$root/CMakeLists.txt")
lower=$(echo "$name" | tr '[:upper:]' '[:lower:]')
bundle=$build/$name.ofx.bundle
[ -f "$bundle/Contents/Resources/depth.onnx" ] || { echo "the bundle has no depth map file" >&2; exit 1; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cp -r "$bundle" "$tmp/"
# the compiler writes the folder it lives in into the plugin, which is no use to others
"${ROCKY_TOOLS:-$root/build/tools/gcc}/bin/patchelf" --remove-rpath "$tmp/$name.ofx.bundle/Contents/Linux-x86-64/$name.ofx"
strip --strip-unneeded "$tmp/$name.ofx.bundle/Contents/Linux-x86-64/$name.ofx"
chmod -R u=rwX,go=rX "$tmp/$name.ofx.bundle"

cat > "$tmp/p.spec" <<S
Name: $lower-ofx
Version: $version
Release: 1
Summary: Vintage lens looks for DaVinci Resolve
License: MPL-2.0
Vendor: $maker
BuildArch: x86_64
AutoReqProv: no
Requires: glibc >= 2.28
%description
Vintage lenses, anamorphics and cinema filters for DaVinci Resolve.
Lens names only say what a look is matched to. Not affiliated with or endorsed by the lens makers.
%install
mkdir -p %{buildroot}/usr/OFX/Plugins
cp -r "$tmp/$name.ofx.bundle" %{buildroot}/usr/OFX/Plugins/
%files
%defattr(-, root, root, -)
%dir /usr/OFX
%dir /usr/OFX/Plugins
/usr/OFX/Plugins/$name.ofx.bundle
S
# old enough packing for Rocky 8, and nothing about this machine inside
rpmbuild -bb --quiet --define "_topdir $tmp/rpm" --define "_binary_payload w6.gzdio" --define "_build_id_links none" \
    --define "__os_install_post %{nil}" --define "debug_package %{nil}" --define "_buildhost localhost" "$tmp/p.spec"
cp "$tmp"/rpm/RPMS/x86_64/*.rpm "$out/$name-$version-RockyLinux.rpm"

# The Arch package, made by hand so that it does not take an Arch system to build it.
arch=$tmp/arch
mkdir -p "$arch/usr/OFX/Plugins"
chmod 755 "$arch" "$arch/usr" "$arch/usr/OFX" "$arch/usr/OFX/Plugins"
cp -r "$tmp/$name.ofx.bundle" "$arch/usr/OFX/Plugins/"
cat > "$arch/.PKGINFO" <<P
pkgname = $lower-ofx
pkgbase = $lower-ofx
xdata = pkgtype=pkg
pkgver = $version-1
pkgdesc = Vintage lens looks for DaVinci Resolve. Not affiliated with or endorsed by the lens makers
url = https://github.com/NVMDCorporation/thorium-plugin
builddate = $(date +%s)
packager = $maker
size = $(find "$arch/usr" -type f -printf '%s\n' | awk '{ n += $1 } END { print n }')
arch = x86_64
license = MPL-2.0
depend = glibc>=2.28
depend = gcc-libs
optdepend = ocl-icd: use the graphics card through OpenCL
optdepend = opencl-driver: use the graphics card through OpenCL
P
cat > "$arch/.INSTALL" <<P
post_install() {
    echo "Restart DaVinci Resolve and look in Effects, OpenFX, for $name."
}
post_upgrade() {
    echo "Restart DaVinci Resolve to use the new version of $name."
}
P
chmod 644 "$arch/.PKGINFO" "$arch/.INSTALL"
(
    cd "$arch"
    bsdtar -czf .MTREE --format=mtree --uid 0 --gid 0 \
        --options='!all,use-set,type,uid,gid,mode,time,size,sha256,link' .PKGINFO .INSTALL usr
    chmod 644 .MTREE
    bsdtar --no-xattrs --no-acls --no-fflags --uid 0 --gid 0 --uname root --gname root -cf - .MTREE .PKGINFO .INSTALL usr
) | zstd -q -19 -T0 -f -o "$out/$name-$version-Arch.pkg.tar.zst"

run=$out/$name-$version-Linux.run
sed -e "s/@NAME@/$name/g" -e "s/@VERSION@/$version/g" "$root/packaging/linux/install.sh" > "$run"
tar -C "$tmp" --owner=0 --group=0 -cz "$name.ofx.bundle" >> "$run"
chmod +x "$run"
ls -l "$out"
