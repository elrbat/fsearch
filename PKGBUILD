pkgname=fsearch-dev
pkgver=0.4.3
pkgrel=1
pkgdesc='Side-by-side development build of FSearch with isolated settings and database'
arch=('x86_64')
url='https://github.com/elrbat/fsearch'
license=('GPL-2.0-or-later')
depends=('gtk3' 'glib2' 'ffmpeg' 'sqlite' 'pcre2' 'icu')
makedepends=('git' 'meson' 'ninja' 'gettext' 'itstool' 'appstream' 'desktop-file-utils' 'pkgconf')
provides=()
conflicts=()
source=("$pkgname::git+https://github.com/elrbat/fsearch.git#tag=v${pkgver}")
sha256sums=('SKIP')

prepare() {
  cd "$srcdir/$pkgname"
  git checkout --detach "v${pkgver}"
  grep -Fq 'fsearch_file_utils_set_development_mode(true);' src/main.c
  grep -Fq 'g_cancellable_cancel' src/fsearch_result_view.c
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
  grep -Fq 'fsearch_file_utils_set_development_mode(true);' "$srcdir/$pkgname/src/main.c"
  grep -Fq 'g_build_filename(g_get_user_data_dir(), "fsearch-dev", NULL)' "$srcdir/$pkgname/src/fsearch_file_utils.c"
  grep -Fq 'g_build_filename(g_get_user_config_dir(), "fsearch-dev", NULL)' "$srcdir/$pkgname/src/fsearch_file_utils.c"
  grep -Fq 'fsearch_result_view_cancel_media_probes' "$srcdir/$pkgname/src/fsearch_window.c"
}

package() {
  DESTDIR="$pkgdir" meson install -C "$srcdir/$pkgname/build" --no-rebuild
}
