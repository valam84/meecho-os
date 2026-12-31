#!/bin/bash
#
# Сборка внешнего кросс-тулчейна для цели aarch64-elf64-minix или, с
# XARCH=x86_64, для x86_64-elf64-minix.
#
#	[XARCH=x86_64] bash build-xtools.sh [binutils|gcc|cxx|headers|all]
#
# Собирает binutils 2.46 и GCC 15.2 из исходников пакетов Ubuntu
# (binutils-source, gcc-15-source) с патчами из port/toolchain/ и ставит
# результат в ~/xtools-aarch64. Дальше его подхватывает build-minix.sh через
# EXTERNAL_TOOLCHAIN.
#
# Почему не тулчейн из дерева: binutils 2.23.2 и GCC 4.8.5 цели aarch64-minix
# не знают и хостовым GCC 15 сами не собираются. Учить их — значит патчить
# код 2013 года дважды: под возраст и под порт. Современный GCC с маленьким
# описанием цели — это два файла в gcc/config и несколько строк в config.gcc.
# Подробности — port/PORTING-LOG.md, этап 1.
#
# Патчи в port/toolchain/ сняты с git-деревьев в ~/xtools-src, где велась
# разработка: cd ~/xtools-src/gcc-15.2.0 && git add -N . && git diff.
#
# Зависимости (apt): gcc-15-source binutils-source libgmp-dev libmpfr-dev
# libmpc-dev libisl-dev flex bison libzstd-dev
#

set -euo pipefail
PORT=$(cd "$(dirname "$0")" && pwd)
SRCDIR=${SRCDIR:-$(cd "$PORT/.." && pwd)}


WHAT="${1:-all}"

# The patches are cumulative: the aarch64 one carries what every MINIX target
# shares (gcc/config/minix.h, stddef.h), the x86_64 one goes on top of it.
XARCH="${XARCH:-aarch64}"
case "${XARCH}" in
aarch64)	MACHINE=evbarm64; EMULATION=aarch64elf_minix; ARCHES="aarch64" ;;
x86_64)		MACHINE=amd64; EMULATION=elf_x86_64; ARCHES="aarch64 x86_64" ;;
*)		echo "XARCH: aarch64 или x86_64, не ${XARCH}" >&2; exit 1 ;;
esac

TARGET=${XARCH}-elf64-minix
PREFIX="${PREFIX:-$HOME/xtools-${XARCH}}"
PREFIX_CXX="${PREFIX_CXX:-$HOME/xtools-${XARCH}-cxx}"
SYSROOT="${SYSROOT:-$HOME/dest-${MACHINE}}"
WORK="${WORK:-$HOME/xtools-build}"
PATCHES="${PATCHES:-$PORT/toolchain}"
JOBS="${JOBS:-$(nproc)}"

BINUTILS_VER=2.46
GCC_VER=15.2.0
BINUTILS_TAR=/usr/src/binutils/binutils-${BINUTILS_VER}.tar.xz
GCC_TAR=/usr/src/gcc-15/gcc-${GCC_VER}.tar.xz

for a in ${ARCHES}; do
	for p in "${PATCHES}/binutils-${BINUTILS_VER}-$a-minix.patch" \
		 "${PATCHES}/gcc-${GCC_VER}-$a-minix.patch"; do
		[ -f "$p" ] || { echo "нет патча $p" >&2; exit 1; }
	done
done

mkdir -p "${WORK}" "${PREFIX}"
# fixincludes требует, чтобы каталог заголовков в sysroot существовал, даже
# пустой; сам он его не создаёт.
mkdir -p "${SYSROOT}/usr/include"

# Each patch leaves a stamp, so a tree unpacked for one architecture takes the
# other's patch instead of being built without it.
unpack() {	# unpack <tarball> <dir>
	local tar="$1" dir="$2" a stamp
	if [ ! -d "${WORK}/${dir}" ]; then
		echo "==> распаковка ${tar}"
		tar -C "${WORK}" -xf "${tar}"
	elif [ ! -f "${WORK}/${dir}/.patched-aarch64" ]; then
		# Unpacked by an older version of this script, which patched
		# for aarch64 and left no stamp.
		touch "${WORK}/${dir}/.patched-aarch64"
	fi
	for a in ${ARCHES}; do
		stamp="${WORK}/${dir}/.patched-$a"
		[ -f "${stamp}" ] && continue
		echo "==> патч ${dir}-$a-minix.patch"
		patch -d "${WORK}/${dir}" -p1 < "${PATCHES}/${dir}-$a-minix.patch"
		touch "${stamp}"
	done
}

build_binutils() {
	unpack "${BINUTILS_TAR}" "binutils-${BINUTILS_VER}"
	local bld="${WORK}/build-binutils-${XARCH}"
	rm -rf "${bld}"; mkdir -p "${bld}"; cd "${bld}"
	"${WORK}/binutils-${BINUTILS_VER}/configure" \
		--target=${TARGET} --prefix="${PREFIX}" --with-sysroot="${SYSROOT}" \
		--disable-nls --disable-werror \
		--disable-gdb --disable-gdbserver --disable-sim --disable-gprofng \
		--disable-libdecnumber --disable-readline
	make -j"${JOBS}"
	make install
	"${PREFIX}/bin/${TARGET}-ld" -V | grep "${EMULATION}" >/dev/null
	echo "==> binutils готов"
}

build_gcc() {
	unpack "${GCC_TAR}" "gcc-${GCC_VER}"
	local bld="${WORK}/build-gcc-${XARCH}"
	rm -rf "${bld}"; mkdir -p "${bld}"; cd "${bld}"
	export PATH="${PREFIX}/bin:${PATH}"
	# Только C и статический libgcc: libc ещё нет, её этот компилятор и
	# будет собирать. --without-headers сам по себе не действует, когда
	# задан --with-sysroot: gcc/configure выставляет inhibit_libc только
	# вместе с --with-newlib. Это документированный способ сказать «libc
	# пока нет»; ни на что другое в C-only сборке с нашей записью в
	# libgcc/config.host он не влияет.
	"${WORK}/gcc-${GCC_VER}/configure" \
		--target=${TARGET} --prefix="${PREFIX}" --with-sysroot="${SYSROOT}" \
		--enable-languages=c --disable-shared --disable-threads \
		--disable-nls --disable-multilib --disable-bootstrap \
		--disable-libssp --disable-libquadmath --disable-libatomic \
		--disable-libgomp --disable-libstdcxx \
		--with-gnu-as --with-gnu-ld --without-headers --with-newlib
	make -j"${JOBS}" all-gcc
	make -j"${JOBS}" all-target-libgcc
	make install-gcc install-target-libgcc
	# With pipefail, grep -q can close the pipe while GCC is still
	# printing macros. Read the entire dump so GCC can finish.
	echo 'int x;' | "${PREFIX}/bin/${TARGET}-gcc" -dM -E - | grep '^#define __minix ' >/dev/null
	echo "==> gcc готов"
}

# The second pass: C and C++ with libstdc++, now that the sysroot has the C
# library (Mesa's GLSL compiler and state tracker are C++, stage 11.6).  It
# goes to a prefix of its own, ~/xtools-aarch64-cxx: the first pass is
# what every build uses, and swapping its cc1 and libgcc under them is a
# separate decision.  The same binutils, from the first prefix.
#
# libstdc++ is static and single-threaded (gthr-single): libmthread's
# threads are user-level, switch only in its own calls, and C++ code that
# takes a std::mutex runs to the next such call anyway.  Its target
# configuration is NetBSD's (patch: configure.host, crossconfig.m4).
build_cxx() {
	unpack "${GCC_TAR}" "gcc-${GCC_VER}"
	[ -f "${SYSROOT}/usr/lib/libc.a" ] || {
		echo "нет ${SYSROOT}/usr/lib/libc.a — сначала libc" >&2; exit 1; }
	local bld="${WORK}/build-gcc-cxx-${XARCH}" cxx="${PREFIX_CXX}"
	rm -rf "${bld}"; mkdir -p "${bld}"; cd "${bld}"
	export PATH="${PREFIX}/bin:${PATH}"
	"${WORK}/gcc-${GCC_VER}/configure" \
		--target=${TARGET} --prefix="${cxx}" --with-sysroot="${SYSROOT}" \
		--with-as="${PREFIX}/bin/${TARGET}-as" \
		--with-ld="${PREFIX}/bin/${TARGET}-ld" \
		--enable-languages=c,c++ --disable-shared --disable-threads \
		--disable-nls --disable-multilib --disable-bootstrap \
		--disable-libssp --disable-libquadmath --disable-libatomic \
		--disable-libgomp --disable-libsanitizer --disable-libvtv \
		--disable-libitm --disable-libstdcxx-pch \
		--with-gnu-as --with-gnu-ld
	make -j"${JOBS}" all-gcc
	# fixincludes copies sysroot headers into include-fixed, where they
	# shadow the tree's own (CLAUDE.md, "fixincludes") - and its stdio.h
	# breaks C++ ("typedef _BSD_SIZE_T_ size_t" declares nothing).  Emptied
	# before anything is built against it, and again where it is installed.
	find gcc/include-fixed -mindepth 1 ! -name README -delete
	make -j"${JOBS}" all-target-libgcc
	make -j"${JOBS}" all-target-libstdc++-v3
	make install-gcc install-target-libgcc install-target-libstdc++-v3
	local fixed
	fixed=$(dirname "$("${cxx}/bin/${TARGET}-gcc" -print-libgcc-file-name)")/include-fixed
	find "${fixed}" -mindepth 1 ! -name README -delete
	printf '#include <vector>\nint main(){std::vector<int> v{1,2};return v.size()-2;}\n' |
		"${cxx}/bin/${TARGET}-g++" -static -x c++ - -o "${bld}/cxx-probe"
	echo "==> g++ и libstdc++ готовы в ${cxx}"
}

# GCC creates its private limits.h while the target sysroot is still empty.
# In that bootstrap state it deliberately omits include_next <limits.h>, so
# the compiler never sees such target definitions as SSIZE_MAX and PATH_MAX
# after tree-includes.sh installs them. Recreate the header from the same
# three inputs used by GCC's stmp-int-hdrs rule once the sysroot is populated.
refresh_headers() {
	unpack "${GCC_TAR}" "gcc-${GCC_VER}"
	local gcc="${PREFIX}/bin/${TARGET}-gcc"
	[ -x "$gcc" ] || { echo "нет $gcc — сначала соберите gcc" >&2; exit 1; }
	[ -f "${SYSROOT}/usr/include/limits.h" ] || {
		echo "нет ${SYSROOT}/usr/include/limits.h — сначала установите headers" >&2
		exit 1
	}
	local inc
	inc=$($gcc -print-file-name=include)
	cat "${WORK}/gcc-${GCC_VER}/gcc/limitx.h" \
	    "${WORK}/gcc-${GCC_VER}/gcc/glimits.h" \
	    "${WORK}/gcc-${GCC_VER}/gcc/limity.h" > "${inc}/limits.h"
	echo | "$gcc" -dM -E -include limits.h - | grep '^#define SSIZE_MAX ' >/dev/null
	echo "==> системные limits.h подключены"
}

case "${WHAT}" in
binutils)	build_binutils ;;
gcc)		build_gcc ;;
cxx)		build_cxx ;;
headers)	refresh_headers ;;
all)		build_binutils; build_gcc ;;
*)		echo "usage: $0 [binutils|gcc|cxx|headers|all]" >&2; exit 1 ;;
esac
