#!/bin/sh
# Trim non-essential CPython stdlib modules and C extensions so full CPython 3.x
# fits comfortably in 16 MiB flash images while keeping loose .pyc bytecode fast.
set -eu
target_dir="$1"

pydir=""
for d in "${target_dir}"/usr/lib/python3.*; do
	[ -d "$d" ] || continue
	pydir="$d"
	break
done
[ -n "$pydir" ] || exit 0

# Remove large developer/GUI/legacy stdlib packages and modules
rm -rf \
	"${pydir}/ensurepip" \
	"${pydir}/turtledemo" \
	"${pydir}/turtle.pyc" \
	"${pydir}/idlelib" \
	"${pydir}/tkinter" \
	"${pydir}/unittest" \
	"${pydir}/pydoc_data" \
	"${pydir}/pydoc.pyc" \
	"${pydir}/lib2to3" \
	"${pydir}/test" \
	"${pydir}/_pyrepl" \
	"${pydir}/venv" \
	"${pydir}/zoneinfo" \
	"${pydir}/xmlrpc" \
	"${pydir}/sqlite3" \
	"${pydir}/curses" \
	"${pydir}/dbm" \
	"${pydir}/multiprocessing" \
	"${pydir}/concurrent" \
	"${pydir}/html" \
	"${pydir}/xml" \
	"${pydir}/distutils" \
	"${pydir}/wsgiref" \
	"${pydir}/zipfile" \
	"${pydir}/ctypes" \
	"${pydir}/compression" \
	"${pydir}/asyncio" \
	"${pydir}/email" \
	"${pydir}"/config-3.* \
	"${pydir}/pdb.pyc" \
	"${pydir}/doctest.pyc" \
	"${pydir}/tarfile.pyc" \
	"${pydir}/pickletools.pyc" \
	"${pydir}/profile.pyc" \
	"${pydir}/cProfile.pyc" \
	"${pydir}/trace.pyc" \
	"${pydir}/tabnanny.pyc" \
	"${pydir}/modulefinder.pyc" \
	"${pydir}/imaplib.pyc" \
	"${pydir}/poplib.pyc" \
	"${pydir}/smtplib.pyc" \
	"${pydir}/ftplib.pyc" \
	"${pydir}/mailbox.pyc" \
	"${pydir}/webbrowser.pyc" \
	"${pydir}/cmd.pyc" \
	"${pydir}/bdb.pyc" \
	"${pydir}/timeit.pyc" \
	"${pydir}/_pydecimal.pyc" \
	"${pydir}/decimal.pyc" \
	"${pydir}/difflib.pyc" \
	"${pydir}/fractions.pyc" \
	"${pydir}/statistics.pyc" \
	"${pydir}/antigravity.pyc" \
	"${pydir}/this.pyc" \
	"${pydir}/calendar.pyc" \
	"${pydir}/py_compile.pyc" \
	"${pydir}/compileall.pyc" \
	"${pydir}/ssl.pyc" \
	"${pydir}/optparse.pyc" \
	"${pydir}/_pyio.pyc" \
	"${pydir}/_pydatetime.pyc" \
	"${pydir}/_ast_unparse.pyc" \
	"${pydir}/dis.pyc"

# Keep UTF-8, ASCII, Latin-1, IDNA, and common encodings; drop legacy codepages
if [ -d "${pydir}/encodings" ]; then
	for f in "${pydir}/encodings/"*.pyc; do
		[ -f "$f" ] || continue
		base="$(basename "$f")"
		case "$base" in
			__init__.pyc|aliases.pyc|ascii.pyc|utf_8.pyc|utf_8_sig.pyc|utf_16*.pyc|utf_32*.pyc|latin_1.pyc|idna.pyc|punycode.pyc|raw_unicode_escape.pyc|unicode_escape.pyc|cp437.pyc|cp1252.pyc|hex_codec.pyc|base64_codec.pyc|zlib_codec.pyc)
				;;
			*)
				rm -f "$f"
				;;
		esac
	done
fi

# Keep essential C extensions; drop CJK codecs, ctypes, decimal, xml/expat, etc.
if [ -d "${pydir}/lib-dynload" ]; then
	for f in "${pydir}/lib-dynload/"*.so; do
		[ -f "$f" ] || continue
		base="$(basename "$f")"
		case "$base" in
			_socket.*|_json.*|zlib.*|unicodedata.*|math.*|_struct.*|binascii.*|select.*|fcntl.*|_posixsubprocess.*|array.*|_heapq.*|_bisect.*|_random.*|_sha2.*|_md5.*|_blake2.*|_datetime.*|_csv.*|termios.*|mmap.*|resource.*|grp.*|syslog.*)
				;;
			*)
				rm -f "$f"
				;;
		esac
	done
fi
