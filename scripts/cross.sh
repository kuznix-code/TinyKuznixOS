# scripts/cross.sh - helper for the cross-<triple> package recipes (sourced by scripts/pkg.sh).
#   cross_build TRIPLE KIND     KIND: elf (bare metal: gcc + binutils, no libc) | os (linux/BSD/mingw: stage-1 gcc + binutils + libgcc, no C library)
# Builds binutils (BINUTILS_VERSION, default 2.43.1) and the gcc of the recipe ($SRC) into $PFX with the program prefix TRIPLE-,
# e.g. /usr/bin/riscv64-linux-gnu-gcc.  The host tools (gcc, make, gmp/mpfr/mpc headers or the in-tree downloads) must exist.
# Honest scope: these are compilers for freestanding code (kernels, firmware, bootloaders) and the first stage of a full toolchain;
# a hosted libc (glibc/musl/BSD libc) has to be built on top with the resulting compiler.
cross_build() {
  _t=$1; _k=$2
  _bv=${BINUTILS_VERSION:-2.43.1}
  _bt=$(fetch "https://ftp.gnu.org/gnu/binutils/binutils-$_bv.tar.xz") || return 1
  _bs=$(unpack "$_bt" "cross-binutils-$_t") || return 1
  mkdir -p "$_bs/_b" && (cd "$_bs/_b" && ../configure --target="$_t" --prefix="$PFX" --disable-nls --disable-werror --disable-gprofng --disable-shared --enable-static --with-sysroot &&
    make -j"$JOBS" && make install ${DEST:+DESTDIR=$DEST}) || return 1
  [ -d "$SRC/gmp" ] || (cd "$SRC" && ./contrib/download_prerequisites >/dev/null 2>&1) || true
  mkdir -p "$SRC/_b" && cd "$SRC/_b" || return 1
  PATH="$DEST$PFX/bin:$PATH"; export PATH
  case $_k in
    elf) ../configure --target="$_t" --prefix="$PFX" --disable-nls --disable-shared --disable-threads --disable-multilib --disable-libssp --disable-libquadmath \
           --disable-libgomp --disable-libatomic --without-headers --with-newlib --enable-languages=c,c++ --disable-hosted-libstdcxx ;;
    *)   ../configure --target="$_t" --prefix="$PFX" --disable-nls --disable-shared --disable-threads --disable-multilib --disable-libssp --disable-libquadmath \
           --disable-libgomp --disable-libatomic --disable-libsanitizer --without-headers --with-newlib --enable-languages=c ;;
  esac || return 1
  make -j"$JOBS" all-gcc && make -j"$JOBS" all-target-libgcc && make install-gcc ${DEST:+DESTDIR=$DEST} && make install-target-libgcc ${DEST:+DESTDIR=$DEST}
}
