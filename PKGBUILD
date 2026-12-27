pkgname=fsearch-dev
pkgver=0.4.0
pkgrel=1
pkgdesc='Side-by-side development build of FSearch with isolated settings and database'
arch=('x86_64')
url='https://github.com/elrbat/fsearch'
license=('GPL-2.0-or-later')
depends=('gtk3' 'glib2' 'ffmpeg' 'sqlite' 'pcre2' 'icu')
makedepends=('meson' 'ninja' 'gettext' 'itstool' 'appstream' 'desktop-file-utils' 'pkgconf')
provides=()
conflicts=()
source=()
sha256sums=()

build() {
  meson setup "$srcdir/build" "$startdir" \
    --prefix=/usr \
    --buildtype=release \
    -Dchannel=AUR-devel
  meson compile -C "$srcdir/build"
}

check() {
  meson test -C "$srcdir/build" --print-errorlogs
}

package() {
  DESTDIR="$pkgdir" meson install -C "$srcdir/build" --no-rebuild
}
