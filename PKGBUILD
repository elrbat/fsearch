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
source=("$pkgname::git+https://github.com/elrbat/fsearch.git#commit=a3f955eaaefaa8c54a12aa344327f9809e02de66")
sha256sums=('SKIP')

prepare() {
  cd "$srcdir/$pkgname"
  git checkout --detach a3f955eaaefaa8c54a12aa344327f9809e02de66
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
  strings "$srcdir/$pkgname/build/src/fsearch-dev" | grep -Fx 'fsearch-dev' > /dev/null
}

package() {
  DESTDIR="$pkgdir" meson install -C "$srcdir/$pkgname/build" --no-rebuild
}
