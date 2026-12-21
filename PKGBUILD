# Maintainer: Nicolas Diaz <nico.d5155@outlook.com.ar>
pkgname=omado-git
pkgver=2.0.3.r0.0000000
pkgrel=1
pkgdesc="Ultra-lightweight native task manager with Microsoft To Do sync for Omarchy"
arch=('x86_64' 'aarch64')
url="https://github.com/nicodiaz101/omado"
license=('GPL-3.0-or-later')
install=omado.install
depends=(
    'qt6-base'
    'qt6-declarative'
    'qt6-svg'
    'qtkeychain-qt6'
    'openssl'
)
makedepends=(
    'git'
    'cmake'
    'ninja'
    'gcc'
)
provides=('omado')
conflicts=('omado')
source=("git+https://github.com/nicodiaz101/omado.git")
sha256sums=('SKIP')

pkgver() {
    cd "$srcdir/omado"
    printf "2.0.3.r%s.%s" "$(git rev-list --count HEAD)" "$(git rev-parse --short HEAD)"
}

build() {
    cd "$srcdir/omado"
    cmake -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/usr \
        -DBUILD_TESTING=OFF
    cmake --build build
}

package() {
    cd "$srcdir/omado"
    DESTDIR="$pkgdir" cmake --install build
    # Ensure daemon desktop file is never placed in applications
    rm -f "$pkgdir/usr/share/applications/omado-daemon.desktop"
}
