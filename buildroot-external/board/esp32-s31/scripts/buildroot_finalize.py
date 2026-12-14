#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Link split-role S31P radio XIP images, patch DT extents, and assemble flash."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

BOARDS = ("generic", "coreboard", "korvo")
ARTIFACTS = ("spl_app.bin", "u-boot.itb", "xipImage", "rootfs.squashfs",
             "radio.bin", "radio-split.json")
RADIO_PARTITION_OFFSET = 0x6E000
RADIO_PARTITION_SIZE = 0x1C0000
PAGE_SIZE = 4096
ROLES = (("common", 0), ("wifi", 1), ("bt", 2), ("wpan", 3))


def find_fdtput():
    host_dir = os.environ.get("HOST_DIR")
    if host_dir:
        candidate = Path(host_dir) / "bin" / "fdtput"
        if candidate.is_file():
            return str(candidate)
    found = shutil.which("fdtput")
    if not found:
        raise FileNotFoundError("fdtput not found in HOST_DIR/bin or PATH")
    return found


def build_split_radio(images, kernel, payload, prefix):
    source_root = payload / "source"
    packer = source_root / "tools/build/radio_split_image.py"
    env = os.environ.copy()
    existing_py = env.get("PYTHONPATH")
    env["PYTHONPATH"] = (f"{source_root}:{existing_py}"
                         if existing_py else str(source_root))
    with TemporaryDirectory(prefix="s31-radio-split-") as temp:
        split_dir = Path(temp)
        subprocess.run([
            sys.executable, str(packer),
            "--prefix", prefix,
            "--kernel", str(kernel / "vmlinux"),
            "--payload", str(payload / "radio/linux_radio.partition.o"),
            "--imports", str(payload / "radio/linux-radio-linked-imports.txt"),
            "--iram", str(source_root / "firmware/radio/wifi_sram_symbols.txt"),
            "--output", str(split_dir),
        ], env=env, check=True)

        bundle = bytearray()
        extents = []
        extent_records = {}
        for name, role_id in ROLES:
            data = (split_dir / f"radio-{name}.xip").read_bytes()
            span = (len(data) + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1)
            flash_offset = RADIO_PARTITION_OFFSET + len(bundle)
            bundle.extend(data)
            bundle.extend(b"\xff" * (span - len(data)))
            extents.extend((role_id, flash_offset, span))
            extent_records[name] = {
                "role": role_id,
                "flash_offset": flash_offset,
                "span": span,
                "image_bytes": len(data),
            }
        if len(bundle) > RADIO_PARTITION_SIZE:
            raise ValueError(
                f"split radio bundle ({len(bundle)} bytes) exceeds "
                f"radio partition ({RADIO_PARTITION_SIZE} bytes)")
        (images / "radio.bin").write_bytes(bundle)

        meta = json.loads((split_dir / "radio-split.json").read_text())
        meta["radio_bundle"] = {
            "partition_offset": RADIO_PARTITION_OFFSET,
            "partition_size": RADIO_PARTITION_SIZE,
            "bundle_bytes": len(bundle),
            "extents": extent_records,
        }
        (images / "radio-split.json").write_text(json.dumps(meta, indent=2) + "\n")
    return extents


def patch_board_dtbs(images, boards, extents):
    fdtput = find_fdtput()
    values = [str(v) for v in extents]
    for board in boards:
        dtb = images / f"esp32s31-{board}.dtb"
        subprocess.run(
            [fdtput, "-t", "u", str(dtb), "/soc/radio",
             "espressif,cramfs-xip-extents", *values],
            check=True)


def assemble_flash(boards):
    template = (Path(__file__).resolve().parents[1] / "genimage.cfg").read_text()
    flash_type, flash_template = template.split("\nimage ", maxsplit=1)
    configs = [flash_type]
    artifacts = []
    for board in boards:
        dtb = f"esp32s31-{board}.dtb"
        image = f"s31-{board}_full_flash.bin"
        rootfs = "rootfs-generic.squashfs" if board == "generic" else "rootfs.squashfs"
        configs.append("\nimage " + flash_template.replace("@FLASH_IMAGE@", image)
                       .replace("@BOARD_DTB@", dtb).replace("@BOARD_ROOTFS@", rootfs))
        if board == "generic":
            artifacts.append(rootfs)
        artifacts.extend((dtb, image))
    with TemporaryDirectory(prefix="s31-genimage-") as temp:
        config = Path(temp) / "genimage.cfg"
        config.write_text("".join(configs))
        subprocess.run([os.environ["S31_GENIMAGE_SCRIPT"], "-c", str(config)], check=True)
    return artifacts


def finalize(output, board):
    images = output / "images"
    kernel = Path(os.environ["S31_LINUX_DIR"])
    payload = Path(os.environ["S31_FIRMWARE_DIR"])
    boards = (board,) if board else BOARDS
    extents = build_split_radio(images, kernel, payload, os.environ["S31_CROSS_COMPILE"])
    patch_board_dtbs(images, boards, extents)
    board_artifacts = assemble_flash(boards)
    with (images / "SHA256SUMS").open("w") as checksums:
        subprocess.run(["sha256sum", *ARTIFACTS, *board_artifacts], cwd=images,
                       stdout=checksums, check=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--board", choices=BOARDS)
    args = parser.parse_args()
    finalize(args.output.resolve(), args.board)
