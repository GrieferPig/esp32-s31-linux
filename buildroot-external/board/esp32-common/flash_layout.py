#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Generate and validate the shared native ESP32 NOR image geometry."""
import argparse
import hashlib
import os
import struct
import subprocess
from dataclasses import dataclass
from pathlib import Path
from tempfile import NamedTemporaryFile

XIP_BASE = 0x40000000
MAPPED_SIZE = 16 << 20
SPL_OFFSET = 0x2000
FIT_OFFSET = 0xE000
P4_UBOOT_OFFSET = 0xF000
DTB_OFFSET = 0x5E000
RADIO_OFFSET = 0x6E000
S31_PERSIST_OFFSET = 0x22E000
KERNEL_OFFSET = 0x400000
ROOTFS_OFFSET = 0xA00000
PERSIST_ERASE_BLOCK = 0x2000
PERSIST_MIN_SIZE = 5 * PERSIST_ERASE_BLOCK  # JFFS2 requires at least five erase blocks.
PAGE = 0x10000


def spl_for_capacity(spl, size):
    """Set the unsigned ESP image header capacity without rebuilding SPL."""
    capacity_bits = {16 << 20: 0x40, 32 << 20: 0x50}[size]
    if len(spl) < 32 or spl[0] != 0xE9 or not 1 <= spl[1] <= 16:
        raise ValueError("expected an ESP ROM bootloader image")
    if spl[3] & 0xF0 == capacity_bits:
        return spl
    if spl[23] != 1:
        raise ValueError("cannot resize an SPL without an appended digest")
    end = 24  # Main and extended ESP image headers.
    for _ in range(spl[1]):
        if end + 8 > len(spl):
            raise ValueError("truncated SPL segment header")
        end += 8 + struct.unpack_from("<I", spl, end + 4)[0]
    # The checksum follows the segments, padded to the end of a 16-byte block.
    digest_at = (end + 16) & ~15
    if digest_at + 32 != len(spl):
        raise ValueError("cannot resize a padded or signed SPL image")
    if hashlib.sha256(spl[:digest_at]).digest() != spl[digest_at:]:
        raise ValueError("original SPL digest does not match")
    header = spl[:3] + bytes((capacity_bits | (spl[3] & 0x0F),))
    payload = header + spl[4:digest_at]
    return payload + hashlib.sha256(payload).digest()


@dataclass(frozen=True)
class Layout:
    soc: str
    image_size: int
    persist: int
    rootfs: int

    @classmethod
    def from_options(cls, soc, mib=None, persist=None, rootfs=None):
        if soc not in ("p4", "s31"):
            raise ValueError(f"unknown SoC: {soc}")
        mib = int(os.getenv("ESP32_FLASH_MIB", "16"), 0) if mib is None else mib
        persist = int(os.getenv("ESP32_PERSIST_OFFSET", "0"), 0) if persist is None else persist
        rootfs = int(os.getenv("ESP32_ROOTFS_OFFSET", str(ROOTFS_OFFSET)), 0) if rootfs is None else rootfs
        first = RADIO_OFFSET if soc == "p4" else S31_PERSIST_OFFSET
        persist = persist or first
        if mib not in (16, 32):
            raise ValueError("Flash capacity must be 16 or 32 MiB")
        last = KERNEL_OFFSET - PERSIST_MIN_SIZE
        if not first <= persist <= last or persist % PERSIST_ERASE_BLOCK:
            raise ValueError(f"persist must be 8 KiB-aligned in {first:#x}..{last:#x}")
        if not 0x500000 <= rootfs <= 0xF00000 or rootfs % PAGE:
            raise ValueError("rootfs must be 64 KiB-aligned in 0x500000..0xf00000")
        return cls(soc, mib << 20, persist, rootfs)

    @property
    def rootfs_size(self):
        return MAPPED_SIZE - self.rootfs

    def partitions(self):
        yield "spl", SPL_OFFSET, FIT_OFFSET
        yield ("u-boot" if self.soc == "p4" else "u-boot-fit"), FIT_OFFSET, DTB_OFFSET
        yield "dtb", DTB_OFFSET, RADIO_OFFSET
        if self.soc == "s31":
            yield "radio-bundle", RADIO_OFFSET, S31_PERSIST_OFFSET
        yield "persist", self.persist, KERNEL_OFFSET
        yield ("kernel" if self.soc == "p4" else "linux"), KERNEL_OFFSET, self.rootfs
        yield "rootfs", self.rootfs, MAPPED_SIZE
        if self.image_size > MAPPED_SIZE:
            yield "storage", MAPPED_SIZE, self.image_size


def write_flash_image(output, capacity, entries):
    """Write checked offset/payload/limit triples to one erased NOR image."""
    entries = sorted(entries, key=lambda entry: entry[0])
    previous = 0
    for offset, data, limit in entries:
        if not previous <= offset < capacity or not 0 < len(data) <= limit - offset:
            raise ValueError(f"Flash payload out of range: {offset:#x}+{len(data):#x}")
        if limit > capacity:
            raise ValueError(f"Flash slot exceeds physical image size: {limit:#x}")
        previous = offset + len(data)
    erased_chunk = b"\xff" * (1 << 20)
    with NamedTemporaryFile(prefix=output.name + ".", dir=output.parent,
                            delete=False) as image:
        try:
            os.fchmod(image.fileno(), 0o644)
            for offset in range(0, capacity, len(erased_chunk)):
                image.write(erased_chunk[:capacity - offset])
            for offset, data, _ in entries:
                image.seek(offset)
                image.write(data)
            image.close()
            os.replace(image.name, output)
        finally:
            Path(image.name).unlink(missing_ok=True)


def get(dtb, opts, *args):
    return subprocess.check_output(["fdtget", *opts, str(dtb), *args], text=True).strip()


def put(*args):
    subprocess.run(["fdtput", *map(str, args)], check=True)


def flash_node(dtb, soc):
    """Find the NOR device by binding, independent of its DT hierarchy."""
    compatible = f"espressif,esp32{soc}-flash-mtd"
    pending = ["/"]
    found = []
    while pending:
        node = pending.pop()
        if compatible in get(dtb, ["-t", "s", "-d", ""], node, "compatible").split():
            found.append(node)
        pending.extend(node.rstrip("/") + "/" + c
                       for c in get(dtb, ["-l"], node).splitlines())
    if len(found) != 1:
        raise ValueError(f"expected exactly one {compatible} node, got {found}")
    return found[0]


def update_dtb(dtb, layout):
    """Set fixed partitions from the image layout, not from a second DT table.

    Preserve board-specific flash resources and auxiliary flash properties.
    Inline references to these generated partitions are not supported; boards
    that need to refer to partitions should use their stable MTD labels.
    """
    flash = flash_node(dtb, layout.soc)
    parent = flash + "/partitions"
    if tuple(int(v, 16) for v in get(dtb, ["-t", "x"], flash, "reg").split()) != (XIP_BASE, MAPPED_SIZE):
        raise ValueError("DTB flash reg must describe the 16 MiB mapped aperture")
    if "partitions" in get(dtb, ["-l"], flash).splitlines():
        for table in ("__symbols__", "aliases"):
            if table in get(dtb, ["-l"], "/").splitlines():
                for prop in get(dtb, ["-p"], "/" + table).splitlines():
                    path = get(dtb, ["-t", "s"], "/" + table, prop)
                    if path.startswith(parent + "/"):
                        raise ValueError(f"{prop} references a generated partition: {path}")
        put("-r", dtb, parent)
    put("-c", dtb, parent)
    put("-t", "s", dtb, parent, "compatible", "fixed-partitions")
    put("-t", "x", dtb, parent, "#address-cells", "1")
    put("-t", "x", dtb, parent, "#size-cells", "1")
    # libfdt inserts at the head; reverse creation leaves MTD numbering stable.
    for label, start, end in reversed(tuple(layout.partitions())):
        node = f"{parent}/partition@{start:x}"
        put("-c", dtb, node)
        put("-t", "s", dtb, node, "label", label)
        put("-t", "x", dtb, node, "reg", f"{start:x}", f"{end - start:x}")
        if label == "rootfs":
            put(dtb, node, "linux,rootfs")
        if label not in ("persist", "storage"):
            put(dtb, node, "read-only")
        elif label == "persist":
            put("-t", "x", dtb, node, "linux,erase-block-size",
                f"{PERSIST_ERASE_BLOCK:x}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("soc", choices=("s31", "p4"))
    parser.add_argument("--update-dtb", type=Path)
    parser.add_argument("--rootfs-size", action="store_true")
    args = parser.parse_args()
    try:
        layout = Layout.from_options(args.soc)
        if args.update_dtb:
            update_dtb(args.update_dtb, layout)
        if args.rootfs_size:
            print(layout.rootfs_size)
    except (ValueError, subprocess.CalledProcessError) as ex:
        parser.error(str(ex))
