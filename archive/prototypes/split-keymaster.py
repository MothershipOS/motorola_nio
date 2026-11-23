#!/usr/bin/env python3
"""Split the nio's signed keymaster partition image for the QSEE app loader."""

import argparse
from pathlib import Path

from elftools.elf.elffile import ELFFile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path, help="local keymaster.mbn from the nio")
    parser.add_argument("output", type=Path, help="new directory for the split images")
    args = parser.parse_args()

    with args.image.open("rb") as image:
        elf = ELFFile(image)
        segments = list(elf.iter_segments())
        if elf.elfclass != 64 or elf["e_machine"] != "EM_AARCH64" or len(segments) < 3:
            parser.error("expected the nio's signed AArch64 Keymaster ELF")
        segment_types = [(segment["p_flags"] >> 24) & 7 for segment in segments[:2]]
        if segment_types != [7, 2]:
            parser.error("expected the program headers followed by the signed hash segment")
        size = args.image.stat().st_size
        for segment in segments:
            if segment["p_offset"] + segment["p_filesz"] > size:
                parser.error("a program segment runs past the end of the input")
        parts = [segment.data() for segment in segments]

    args.output.mkdir()
    (args.output / "keymaster64.mdt").write_bytes(parts[0] + parts[1])
    for index, part in enumerate(parts):
        (args.output / f"keymaster64.b{index:02d}").write_bytes(part)


if __name__ == "__main__":
    main()
