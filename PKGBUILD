pkgname=fsearch-dev
pkgver=0.4.0
pkgrel=1
pkgdesc='Side-by-side development build of FSearch with isolated settings and database'
arch=('x86_64')
url='https://github.com/elrbat/fsearch'
license=('GPL-2.0-or-later')
depends=('gtk3' 'glib2' 'ffmpeg' 'sqlite' 'pcre2' 'icu')
makedepends=('git' 'meson' 'ninja' 'gettext' 'itstool' 'appstream' 'desktop-file-utils' 'pkgconf')
provides=()
conflicts=()
source=("$pkgname::git+https://github.com/elrbat/fsearch.git#commit=390649eacd335ac9d128428dfaaf3e8fbac47e9c")
sha256sums=('SKIP')

prepare() {
  cd "$srcdir/$pkgname"
  git checkout --detach 390649eacd335ac9d128428dfaaf3e8fbac47e9c
  grep -Fq 'isolate_development_xdg_directories' src/main.c
}

build() {
  meson setup "$srcdir/$pkgname/build" "$srcdir/$pkgname" \
    --prefix=/usr \
    --buildtype=release \
    -Dchannel=AUR-devel
  meson compile -C "$srcdir/$pkgname/build"
}

check() {
  meson test -C "$srcdir/$pkgname/build" --print-errorlogs
  grep -Fq 'g_build_filename(base, "fsearch-dev", NULL)' "$srcdir/$pkgname/src/main.c"
  grep -Fq 'isolate_development_xdg_directories();' "$srcdir/$pkgname/src/main.c"
}

package() {
  DESTDIR="$pkgdir" meson install -C "$srcdir/$pkgname/build" --no-rebuild
}
