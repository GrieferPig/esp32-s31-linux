#!/bin/sh
# Rebuild prebuilt toolchain shared libraries (musl libc.so and libatomic.so.1)
# with 64 KiB ELF PT_LOAD alignment so dynamic executables run cleanly on the
# 64 KiB-page ESP32-P4 kernel, and mark non-interpreter .so files 0644 so
# mkcramfs compresses them instead of padding each library to 64 KiB XIP pages.
set -eu

target_dir="$1"
: "${HOST_DIR:?HOST_DIR must be set by Buildroot}"
: "${BUILD_DIR:?BUILD_DIR must be set by Buildroot}"

CC=""
for c in "${HOST_DIR}"/bin/riscv32-*-linux-musl-gcc; do
	[ -x "$c" ] || continue
	CC="$c"
	break
done
[ -n "$CC" ] || { echo "ERROR: riscv32 musl gcc not found in ${HOST_DIR}/bin" >&2; exit 1; }
PREFIX="${CC%gcc}"
STRIP="${PREFIX}strip"
READELF="readelf"
SYSROOT="$("$CC" -print-sysroot)"
PAGE_LDFLAGS="-Wl,-z,max-page-size=0x10000 -Wl,-z,common-page-size=0x10000"

# Drop unused C++ bindings and runtime libraries if nothing else needs them.
rm -f "${target_dir}"/usr/lib/libgpiodcxx.so*
need_libstdcpp=0
need_libgcc=0
for f in $(find "${target_dir}" -type f \( -name "*.so*" -o -perm /111 \)); do
	case "$f" in
		*/libstdc++.so*|*/libgcc_s.so*) continue ;;
	esac
	needed="$("$READELF" -d "$f" 2>/dev/null | grep '(NEEDED)' || true)"
	case "$needed" in
		*libstdc++.so*) need_libstdcpp=1 ;;
	esac
	case "$needed" in
		*libgcc_s.so*) need_libgcc=1 ;;
	esac
done
if [ "$need_libstdcpp" -eq 0 ]; then
	rm -f "${target_dir}"/lib/libstdc++.so* "${target_dir}"/usr/lib/libstdc++.so*
fi
if [ "$need_libgcc" -eq 0 ]; then
	rm -f "${target_dir}"/lib/libgcc_s.so* "${target_dir}"/usr/lib/libgcc_s.so*
fi

# 1. Rebuild musl 1.2.5 libc.so with 64 KiB PT_LOAD alignment.
MUSL_VER="1.2.5"
MUSL_SHA256="a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4"
MUSL_TAR="${BUILD_DIR}/musl-${MUSL_VER}.tar.gz"
if [ ! -f "$MUSL_TAR" ]; then
	curl -fsSL --connect-timeout 15 --max-time 60 "https://sources.buildroot.net/musl/musl-${MUSL_VER}.tar.gz" -o "${MUSL_TAR}.tmp" || \
		curl -fsSL --connect-timeout 15 --max-time 60 "https://musl.libc.org/releases/musl-${MUSL_VER}.tar.gz" -o "${MUSL_TAR}.tmp"
	echo "${MUSL_SHA256}  ${MUSL_TAR}.tmp" | sha256sum -c - >/dev/null
	mv "${MUSL_TAR}.tmp" "$MUSL_TAR"
fi

MUSL_WORK="${BUILD_DIR}/p4-musl-64k"
if [ ! -f "${MUSL_WORK}/lib/libc.so" ]; then
	rm -rf "$MUSL_WORK"
	mkdir -p "$MUSL_WORK"
	tar -xzf "$MUSL_TAR" -C "$MUSL_WORK" --strip-components=1
	(
		cd "$MUSL_WORK"
		CC="$CC" \
		CFLAGS="-Os -march=rv32imac_zicsr_zifencei -mabi=ilp32" \
		LDFLAGS="$PAGE_LDFLAGS" \
		./configure --target=riscv32 --prefix=/usr --disable-static
		make -j"$(nproc)" lib/libc.so >/dev/null
	)
fi
install -D -m 0755 "${MUSL_WORK}/lib/libc.so" "${target_dir}/usr/lib/libc.so"
"$STRIP" --strip-unneeded "${target_dir}/usr/lib/libc.so"

# 2. Relink libatomic.so.1 from static libatomic.a with 64 KiB PT_LOAD alignment.
if [ -f "${target_dir}/lib/libatomic.so.1.2.0" ] || [ -f "${target_dir}/usr/lib/libatomic.so.1.2.0" ]; then
	LIBATOMIC_A="${SYSROOT}/lib/libatomic.a"
	[ -f "$LIBATOMIC_A" ] || { echo "ERROR: missing $LIBATOMIC_A" >&2; exit 1; }
	ATOMIC_OUT="${BUILD_DIR}/p4-libatomic.so.1.2.0"
	"$CC" -shared -nostdlib \
		-Wl,-soname,libatomic.so.1 \
		-Wl,--whole-archive "$LIBATOMIC_A" -Wl,--no-whole-archive \
		$PAGE_LDFLAGS \
		-o "$ATOMIC_OUT" \
		-lc -lgcc
	"$STRIP" --strip-unneeded "$ATOMIC_OUT"
	for dst in "${target_dir}/lib/libatomic.so.1.2.0" "${target_dir}/usr/lib/libatomic.so.1.2.0"; do
		[ -f "$dst" ] && install -m 0644 "$ATOMIC_OUT" "$dst"
	done
fi

# 3. Mark non-interpreter shared libraries 0644 so CramFS compresses them.
find "${target_dir}" -type f -name "*.so*" ! -name "libc.so" ! -name "ld-musl*" -exec chmod 0644 {} +

# 4. Verify every ELF in target has 64 KiB PT_LOAD alignment.
bad=0
for f in $(find "${target_dir}" -type f \( -name "*.so*" -o -perm /111 \)); do
	aligns="$("$READELF" -lW "$f" 2>/dev/null | awk '$1=="LOAD"{print $NF}' | sort -u | tr '\n' ' ')"
	[ -n "$aligns" ] || continue
	case "$aligns" in
		"0x10000 "|"0x10000") ;;
		*)
			echo "ERROR: non-64KiB ELF alignment ($aligns) in $f" >&2
			bad=1
			;;
	esac
done
[ "$bad" -eq 0 ] || exit 1
