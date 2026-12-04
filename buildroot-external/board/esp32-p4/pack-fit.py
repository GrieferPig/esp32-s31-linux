#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Pack a standard fixed-position external-data FIT into the original P4 slots.
No IDF loader/app is installed. No flash device or network is accessed.
"""

import argparse
import hashlib
import struct
import sys
import subprocess
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "esp32-common"))
from flash_layout import (  # noqa: E402
    DTB_OFFSET, FIT_OFFSET, KERNEL_OFFSET, Layout, P4_UBOOT_OFFSET,
    RADIO_OFFSET, ROOTFS_OFFSET, SPL_OFFSET, XIP_BASE, spl_for_capacity, update_dtb,
    write_flash_image,
)


def run(*cmd):
    return subprocess.check_output([str(x) for x in cmd], text=True).strip()


p = argparse.ArgumentParser()
for key in ("spl", "uboot", "linux", "dtb", "out"):
    p.add_argument(key, type=Path)
p.add_argument("--native-mmu", action="store_true")
p.add_argument("--mkimage", default="mkimage")
p.add_argument("--rootfs", required=True, type=Path)
p.add_argument("--flash-mib", type=lambda value: int(value, 0))
p.add_argument("--persist-offset", type=lambda value: int(value, 0))
p.add_argument("--rootfs-offset", type=lambda value: int(value, 0))
a = p.parse_args()
out = a.out.resolve()
out.mkdir(parents=True, exist_ok=True)
try:
    layout = Layout.from_options("p4", a.flash_mib, a.persist_offset, a.rootfs_offset)
except ValueError as ex:
    p.error(str(ex))
uboot_dest = 0x4FF40000
spl_entry = 0x4FF6B000
if a.native_mmu:
    fit_off, uboot_off, dtb_off = FIT_OFFSET, P4_UBOOT_OFFSET, DTB_OFFSET
    kernel_off, rootfs_off, rootfs_size = KERNEL_OFFSET, layout.rootfs, layout.rootfs_size
    kernel_limit = rootfs_off - kernel_off
else:
    if layout.persist != RADIO_OFFSET or layout.rootfs != ROOTFS_OFFSET:
        p.error("custom partition offsets require native P4 MMU")
    # The legacy NOMMU firmware bundle retains its existing coordinates.
    fit_off, uboot_off, dtb_off = 0xF0000, 0x100000, 0xB00000
    kernel_off, rootfs_off, rootfs_size = 0x200000, 0xC00000, 0x300000
    kernel_limit = dtb_off - kernel_off
spl = a.spl.read_bytes()
if len(spl) > 32:
    chip_id, _, min_rev, max_rev = struct.unpack_from("<HBHH", spl, 12)
else:
    chip_id, min_rev, max_rev = 0, 0, 0
if not (
    32 < len(spl) <= fit_off - SPL_OFFSET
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
try:
    spl = spl_for_capacity(spl, layout.image_size)
except ValueError as ex:
    p.error(str(ex))
rootfs = a.rootfs.read_bytes()
if not 96 <= len(rootfs) <= rootfs_size:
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
    dtb = t / "board.dtb"
    dtb.write_bytes(a.dtb.read_bytes())
    if a.native_mmu:
        try:
            update_dtb(dtb, layout)
        except (ValueError, subprocess.CalledProcessError) as ex:
            p.error(str(ex))
    devices = [
        ("uboot", a.uboot, "standalone", "u-boot", uboot_off, uboot_dest, 0x2B000),
        ("linux", a.linux, "kernel", "linux", kernel_off,
         XIP_BASE + kernel_off, kernel_limit),
        ("dtb", dtb, "flat_dt", "linux", dtb_off, XIP_BASE + dtb_off, 0x10000),
    ]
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
    if len(header) > uboot_off - fit_off:
        raise ValueError("oversized FIT header")
    end = max(off + len(stored[name]) for name, _, _, _, off, _, _ in devices)
    fit = bytearray(b"\xff" * (end - fit_off))
    fit[: len(header)] = header
    for name, _, _, _, off, _, _ in devices:
        payload = stored[name]
        fit[off - fit_off : off - fit_off + len(payload)] = payload
    (out / "p4-fit-header.dtb").write_bytes(header)
    (out / "p4-fit-linux.bin").write_bytes(stored["linux"])
    (out / "p4.itb").write_bytes(fit)
    write_flash_image(out / "p4_full_flash.bin", layout.image_size, (
        (SPL_OFFSET, spl, fit_off),
        (fit_off, fit, rootfs_off),
        (rootfs_off, rootfs, rootfs_off + rootfs_size),
    ))
