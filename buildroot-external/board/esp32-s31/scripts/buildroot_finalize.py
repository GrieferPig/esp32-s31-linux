#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Link the board radio image and assemble the shared NOR layout."""
import argparse
import os
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "esp32-common"))
from flash_layout import (  # noqa: E402
    Layout, spl_for_capacity, update_dtb, write_flash_image,
)

BOARDS = ("generic", "coreboard", "korvo")
ARTIFACTS = ("spl_app.bin", "u-boot.itb", "xipImage", "rootfs.squashfs",
             "radio.bin", "radio.json")


def assemble_flash(boards, images):
    layout = Layout.from_options("s31")
    variant = "-32m" if layout.image_size == 32 << 20 else ""
    artifacts = []
    spl = spl_for_capacity((images / "spl_app.bin").read_bytes(), layout.image_size)
    for board in boards:
        dtb = f"esp32s31-{board}.dtb"
        image = f"s31-{board}{variant}_full_flash.bin"
        update_dtb(images / dtb, layout)
        rootfs = "rootfs-generic.squashfs" if board == "generic" else "rootfs.squashfs"
        inputs = {"u-boot-fit": "u-boot.itb", "dtb": dtb,
                  "radio-bundle": "radio.bin", "linux": "xipImage",
                  "rootfs": rootfs}
        entries = []
        for label, start, end in layout.partitions():
            if label == "spl":
                entries.append((start, spl, end))
            elif label in inputs:
                entries.append((start, (images / inputs[label]).read_bytes(), end))
        write_flash_image(images / image, layout.image_size, entries)
        if board == "generic":
            artifacts.append(rootfs)
        artifacts.extend((dtb, image))
    return artifacts


def finalize(output, board):
    import radio_image

    images = output / "images"
    kernel = Path(os.environ["S31_LINUX_DIR"])
    payload = Path(os.environ["S31_FIRMWARE_DIR"])
    args = argparse.Namespace(
        prefix=os.environ["S31_CROSS_COMPILE"], kernel=kernel / "vmlinux",
        payload=payload / "radio/linux_radio.localized.o",
        imports=payload / "radio/linux-radio-linked-imports.txt",
        sram_symbols=payload / "source/firmware/radio/wifi_sram_symbols.txt",
        output=images / "radio.bin")
    radio_image.build(args)
    board_artifacts = assemble_flash((board,) if board else BOARDS, images)
    with (images / "SHA256SUMS").open("w") as checksums:
        subprocess.run(["sha256sum", *ARTIFACTS, *board_artifacts], cwd=images,
                       stdout=checksums, check=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--board", choices=BOARDS)
    args = parser.parse_args()
    try:
        finalize(args.output.resolve(), args.board)
    except ValueError as ex:
        parser.error(str(ex))
