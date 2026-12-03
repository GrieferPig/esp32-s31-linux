#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Pack a standard fixed-position external-data FIT into the original P4 slots.
No IDF loader/app is installed. No flash device or network is accessed.
"""

import argparse
import hashlib
import struct
import subprocess
import tempfile
from pathlib import Path


def run(*cmd):
    return subprocess.check_output([str(x) for x in cmd], text=True).strip()


p = argparse.ArgumentParser()
for key in ("spl", "uboot", "linux", "dtb", "out"):
    p.add_argument(key, type=Path)
p.add_argument("--native-mmu", action="store_true")
p.add_argument("--mkimage", default="mkimage")
p.add_argument("--rootfs", required=True, type=Path)
a = p.parse_args()
out = a.out.resolve()
out.mkdir(parents=True, exist_ok=True)
fit_off, capacity = 0xF0000, 16 << 20
uboot_dest = 0x4FF40000
spl_entry = 0x4FF6B000
devices = [
    ("uboot", a.uboot, "standalone", "u-boot", 0x100000, uboot_dest, 0x2B000),
    ("linux", a.linux, "kernel", "linux", 0x200000, 0x40200000, 0x900000),
    ("dtb", a.dtb, "flat_dt", "linux", 0xB00000, 0x40B00000, 0x10000),
]
spl = a.spl.read_bytes()
if len(spl) > 32:
    chip_id, _, min_rev, max_rev = struct.unpack_from("<HBHH", spl, 12)
else:
    chip_id, min_rev, max_rev = 0, 0, 0
if not (
    32 < len(spl) <= fit_off - 0x2000
    and spl[:2] == b"\xe9\x01"
    and struct.unpack_from("<I", spl, 4)[0] == spl_entry
    and chip_id == 0x12
    and min_rev <= 103
    and max_rev >= 300
):
    p.error("expected direct ROM -> universal P4 U-Boot single-segment SPL")
addr, n = struct.unpack_from("<II", spl, 24)
if addr != spl_entry or not 0 < n < 0xB000 or n > len(spl) - 33:
    p.error("SPL segment lies outside its reserved SRAM or ESP image")
rootfs_off = 0xB10000 if a.native_mmu else 0xC00000
persist_off = 0xE80000 if a.native_mmu else 0xF00000
rootfs = a.rootfs.read_bytes()
if not 96 <= len(rootfs) <= persist_off - rootfs_off:
    p.error("root filesystem does not fit the selected flash layout")
if a.native_mmu:
    if rootfs[:4] != struct.pack("<I", 0x28CD3D45):
        p.error("expected a little-endian CramFS image for the MMU kernel")
    if not 96 <= struct.unpack_from("<I", rootfs, 4)[0] <= len(rootfs):
        p.error("invalid CramFS size field")
else:
    if rootfs[:4] != b"hsqs":
        p.error("expected a SquashFS image")
    if not 96 <= struct.unpack_from("<Q", rootfs, 40)[0] <= len(rootfs):
        p.error("invalid SquashFS bytes-used field")
with tempfile.TemporaryDirectory(dir=out) as td:
    t = Path(td)
    nodes = []
    stored = {}
    for name, path, kind, osname, off, dest, limit in devices:
        payload = path.read_bytes()
        if name == "linux":
            if len(payload) < 64 or payload[56:60] != b"RSC\x05":
                p.error("expected a RISC-V Linux xipImage")
            if struct.unpack_from("<Q", payload, 16)[0] != len(payload):
                p.error("XIP Image header must describe the exact NOR payload")
        if not 64 <= len(payload) <= limit:
            p.error(
                f"{name} outside board slot "
                f"({len(payload)} bytes, limit {limit})"
            )
        stored[name] = payload
        (t / (name + ".bin")).write_bytes(payload)
        entry = "" if name == "dtb" else f"entry = <0x{dest:x}>;"
        nodes.append(
            f'{name} {{ description = "{name}"; '
            f'data = /incbin/("{name}.bin");\n'
            f'            type = "{kind}"; arch = "riscv"; '
            f'os = "{osname}"; compression = "none";\n'
            f'            load = <0x{dest:x}>; {entry} '
            'hash-1 { algo = "sha256"; }; };'
        )

    its = t / "p4.its"
    memory_model = "native MMU" if a.native_mmu else "NOMMU"
    its.write_text(
        f'/dts-v1/; / {{ description = "ESP32-P4 universal {memory_model} Linux"; '
        "#address-cells = <1>; images {\n"
        + "\n".join(nodes)
        + '\n}; configurations { default = "p4"; p4 { firmware = "uboot"; '
        'kernel = "linux"; fdt = "dtb"; }; }; };\n'
    )
    compact = t / "compact.itb"
    run(a.mkimage, "-f", its, "-E", "-p", "0x1000", compact)
    original = compact.read_bytes()
    hsize = struct.unpack_from(">I", original, 4)[0]
    hdr = t / "manifest.dtb"
    hdr.write_bytes(original[:hsize])
    for name, path, kind, osname, off, dest, limit in devices:
        node = "/images/" + name
        position = int(
            run("fdtget", "-t", "x", hdr, node, "data-position"), 16
        )
        size = int(run("fdtget", "-t", "x", hdr, node, "data-size"), 16)
        payload = stored[name]
        digest = hashlib.sha256(payload).digest()
        hashed = bytes(
            int(b, 16)
            for b in run(
                "fdtget", "-t", "bx", hdr, node + "/hash-1", "value"
            ).split()
        )
        if (
            hashed != digest
            or size != len(payload)
            or original[position : position + size] != payload
        ):
            raise ValueError(f"mkimage data/hash mismatch: {name}")
        run(
            "fdtput",
            "-t",
            "x",
            hdr,
            node,
            "data-position",
            f"{off - fit_off:x}",
        )
    header = hdr.read_bytes()
    if len(header) > 65536:
        raise ValueError("oversized FIT header")
    end = max(off + len(stored[name]) for name, _, _, _, off, _, _ in devices)
    fit = bytearray(b"\xff" * (end - fit_off))
    fit[: len(header)] = header
    flash = bytearray(b"\xff" * capacity)
    flash[0x2000 : 0x2000 + len(spl)] = spl
    for name, _, _, _, off, _, _ in devices:
        payload = stored[name]
        fit[off - fit_off : off - fit_off + len(payload)] = payload
    flash[fit_off:end] = fit
    flash[rootfs_off : rootfs_off + len(rootfs)] = rootfs
    (out / "p4-fit-header.dtb").write_bytes(header)
    (out / "p4-fit-linux.bin").write_bytes(stored["linux"])
    (out / "p4.itb").write_bytes(fit)
    (out / "p4_full_flash.bin").write_bytes(flash)
