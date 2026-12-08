#!/usr/bin/env python3
"""
FFXIV Penumbra Texture VRAM Optimizer (XIVRender Companion Tool)

Safely scans a Penumbra mod library for oversized, uncompressed B8G8R8A8 / B8G8R8X8
FFXIV .tex files and converts eligible color/diffuse textures to high-quality BC7
(4:1 VRAM savings with near-lossless visual fidelity).

Safety guarantees:
  - Dry-run by default: pass --apply to write changes (with --backup recommended).
  - Never recompresses already-compressed textures (BC1/BC2/BC3/BC4/BC5/BC6H/BC7).
  - Never touches cubemaps, 3D textures, texture arrays, or non-multiple-of-4 sizes.
  - Automatically skips normal maps, mask/multi/id/specular maps, UI, fonts, icons,
    decals, LUTs, and ramps that rely on exact channel layout or uncompressed precision.
  - Uses Microsoft DirectXTex `texconv.exe` for reference-quality BC7 encoding.
"""

from __future__ import annotations

import argparse
import collections
import dataclasses
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile

# FFXIV .tex format identifiers (Lumina / Penumbra / TexTools specification)
FMT_B4G4R4A4 = 0x1440
FMT_B5G5R5A1 = 0x1441
FMT_B8G8R8A8 = 0x1450
FMT_B8G8R8X8 = 0x1451
FMT_BC1      = 0x3420
FMT_BC2      = 0x3430
FMT_BC3      = 0x3431
FMT_BC4      = 0x6120
FMT_BC5      = 0x6230
FMT_BC6H     = 0x6330
FMT_BC7      = 0x6432

FORMAT_NAMES = {
    FMT_B4G4R4A4: "B4G4R4A4",
    FMT_B5G5R5A1: "B5G5R5A1",
    FMT_B8G8R8A8: "B8G8R8A8 (Uncompressed)",
    FMT_B8G8R8X8: "B8G8R8X8 (Uncompressed)",
    FMT_BC1:      "BC1",
    FMT_BC2:      "BC2",
    FMT_BC3:      "BC3",
    FMT_BC4:      "BC4",
    FMT_BC5:      "BC5",
    FMT_BC6H:     "BC6H",
    FMT_BC7:      "BC7",
}

UNCOMPRESSED_TARGETS = {FMT_B8G8R8A8, FMT_B8G8R8X8}

ATTR_TYPE_CUBE = 0x40000000
ATTR_TYPE_3D   = 0x80000000
HEADER_SIZE    = 80

# Path/filename patterns for textures that should NOT be auto-converted because
# they require specific channel packing, normal-map precision, or UI crispness.
SENSITIVE_SUFFIXES = (
    "_n.tex", "_norm.tex", "_normal.tex",
    "_m.tex", "_mask.tex", "_multi.tex",
    "_s.tex", "_spec.tex", "_specular.tex",
    "_id.tex", "_idx.tex", "_index.tex",
    "_o.tex", "_occ.tex",
)
SENSITIVE_SUBSTRINGS = (
    "/ui/", "\\ui\\", "/uld/", "\\uld\\", "/icon/", "\\icon\\",
    "/font/", "\\font\\", "lut", "ramp", "palette", "decal",
    "_normal", "_mask", "_multi",
)

# DXGI_FORMAT constants for DDS DX10 header
DXGI_FORMAT_B8G8R8A8_UNORM = 87
DXGI_FORMAT_BC7_UNORM      = 98


@dataclasses.dataclass
class TexHeader:
    attribute: int
    fmt: int
    width: int
    height: int
    depth: int
    mip_byte: int
    array_size: int
    lod_offsets: tuple[int, int, int]
    surface_offsets: tuple[int, ...]

    @property
    def mip_count(self) -> int:
        return self.mip_byte & 0x7F

    @property
    def is_cube(self) -> bool:
        return bool(self.attribute & ATTR_TYPE_CUBE)

    @property
    def is_3d(self) -> bool:
        return bool(self.attribute & ATTR_TYPE_3D) or self.depth > 1


def parse_tex_header(data: bytes) -> TexHeader | None:
    if len(data) < HEADER_SIZE:
        return None
    attr, fmt, width, height, depth, mip_byte, array_size = struct.unpack_from("<IIHHHBB", data, 0)
    lod_offsets = struct.unpack_from("<3I", data, 0x10)
    surface_offsets = struct.unpack_from("<13I", data, 0x1C)
    if width == 0 or height == 0 or (mip_byte & 0x7F) == 0:
        return None
    return TexHeader(
        attribute=attr,
        fmt=fmt,
        width=width,
        height=height,
        depth=depth,
        mip_byte=mip_byte,
        array_size=array_size,
        lod_offsets=lod_offsets,
        surface_offsets=surface_offsets,
    )


def estimate_vram_bytes(width: int, height: int, mip_count: int, fmt: int) -> int:
    total = 0
    w, h = width, height
    for _ in range(max(1, mip_count)):
        if fmt in (FMT_B8G8R8A8, FMT_B8G8R8X8):
            total += w * h * 4
        elif fmt in (FMT_B4G4R4A4, FMT_B5G5R5A1):
            total += w * h * 2
        elif fmt in (FMT_BC1, FMT_BC4):
            total += max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * 8
        elif fmt in (FMT_BC2, FMT_BC3, FMT_BC5, FMT_BC6H, FMT_BC7):
            total += max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * 16
        else:
            total += w * h * 4
        w = max(1, w // 2)
        h = max(1, h // 2)
    return total


def is_sensitive_texture(rel_path: str) -> bool:
    low = rel_path.lower()
    if any(low.endswith(sfx) for sfx in SENSITIVE_SUFFIXES):
        return True
    if any(sub in low for sub in SENSITIVE_SUBSTRINGS):
        return True
    return False


def write_bgra8_dds(path: pathlib.Path, width: int, height: int, mip0_pixels: bytes) -> None:
    """Write a minimal single-mip DX10 DDS containing raw B8G8R8A8 pixels."""
    pitch = width * 4
    # DDS_HEADER (124 bytes) + DDS_HEADER_DXT10 (20 bytes)
    flags = 0x1 | 0x2 | 0x4 | 0x1000 | 0x8  # CAPS | HEIGHT | WIDTH | PIXELFORMAT | PITCH
    pf_flags = 0x4  # DDPF_FOURCC
    caps = 0x1000   # DDSCAPS_TEXTURE
    header = struct.pack(
        "<4sIIIIIII11I",
        b"DDS ",
        124, flags, height, width, pitch, 0, 1,
        *([0] * 11),
    )
    pixelformat = struct.pack("<II4sIIIII", 32, pf_flags, b"DX10", 0, 0, 0, 0, 0)
    caps_block = struct.pack("<IIIII", caps, 0, 0, 0, 0)
    dx10 = struct.pack("<IIIII", DXGI_FORMAT_B8G8R8A8_UNORM, 3, 0, 1, 0)  # DIMENSION_TEXTURE2D
    path.write_bytes(header + pixelformat + caps_block + dx10 + mip0_pixels)


def read_bc7_dds(path: pathlib.Path) -> tuple[int, int, int, bytes]:
    """Read width, height, mip_count, and raw BC7 mip payload from a DX10 DDS."""
    raw = path.read_bytes()
    if len(raw) < 148 or raw[:4] != b"DDS ":
        raise ValueError("Invalid DDS output from texconv")
    height, width = struct.unpack_from("<II", raw, 12)
    mip_count = max(1, struct.unpack_from("<I", raw, 28)[0])
    fourcc = raw[84:88]
    if fourcc != b"DX10":
        raise ValueError("Expected DX10 DDS header for BC7 output")
    dxgi_fmt = struct.unpack_from("<I", raw, 128)[0]
    if dxgi_fmt != DXGI_FORMAT_BC7_UNORM:
        raise ValueError(f"Unexpected DXGI format {dxgi_fmt} (expected BC7_UNORM={DXGI_FORMAT_BC7_UNORM})")
    return width, height, mip_count, raw[148:]


def build_bc7_tex(orig: TexHeader, width: int, height: int, mip_count: int, payload: bytes) -> bytes:
    """Assemble a valid FFXIV .tex binary with BC7 (0x6432) format and mip offsets."""
    mip_count = min(mip_count, 13)
    offsets = [0] * 13
    cursor = HEADER_SIZE
    w, h = width, height
    expected_bytes = 0
    for i in range(mip_count):
        offsets[i] = cursor
        mip_size = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * 16
        cursor += mip_size
        expected_bytes += mip_size
        w = max(1, w // 2)
        h = max(1, h // 2)
    if len(payload) < expected_bytes:
        raise ValueError(f"BC7 payload truncated ({len(payload)} < {expected_bytes})")
    lod0 = 0
    lod1 = min(1, mip_count - 1)
    lod2 = min(2, mip_count - 1)
    mip_byte = (orig.mip_byte & 0x80) | (mip_count & 0x7F)
    header = struct.pack(
        "<IIHHHBB3I13I",
        orig.attribute,
        FMT_BC7,
        width,
        height,
        1,
        mip_byte,
        max(1, orig.array_size),
        lod0, lod1, lod2,
        *offsets,
    )
    return header + payload[:expected_bytes]


def find_texconv(explicit: str | None) -> str | None:
    if explicit:
        p = pathlib.Path(explicit)
        return str(p) if p.is_file() else None
    here = pathlib.Path(__file__).resolve().parent / "texconv.exe"
    if here.is_file():
        return str(here)
    return shutil.which("texconv.exe") or shutil.which("texconv")


def convert_tex_to_bc7(
    tex_path: pathlib.Path,
    texconv: str,
    max_res: int | None,
    backup_root: pathlib.Path | None,
    penumbra_root: pathlib.Path,
) -> tuple[bool, int, str]:
    data = tex_path.read_bytes()
    hdr = parse_tex_header(data)
    if not hdr or hdr.fmt not in UNCOMPRESSED_TARGETS:
        return False, 0, "skipped"
    mip0_offset = hdr.surface_offsets[0]
    mip0_size = hdr.width * hdr.height * 4
    if mip0_offset < HEADER_SIZE or mip0_offset + mip0_size > len(data):
        return False, 0, "invalid mip0 bounds"
    mip0 = data[mip0_offset : mip0_offset + mip0_size]

    with tempfile.TemporaryDirectory(prefix="xivrender_tex_") as tmp:
        tmp_dir = pathlib.Path(tmp)
        src_dds = tmp_dir / "input.dds"
        write_bgra8_dds(src_dds, hdr.width, hdr.height, mip0)

        cmd = [texconv, "-f", "BC7_UNORM", "-m", "0", "-y", "-nologo", "-o", str(tmp_dir)]
        if max_res and (hdr.width > max_res or hdr.height > max_res):
            scale = min(max_res / hdr.width, max_res / hdr.height)
            new_w = max(4, (int(hdr.width * scale) // 4) * 4)
            new_h = max(4, (int(hdr.height * scale) // 4) * 4)
            cmd.extend(["-w", str(new_w), "-h", str(new_h)])
        cmd.append(str(src_dds))

        proc = subprocess.run(cmd, capture_output=True, text=True)
        out_dds = tmp_dir / "input.dds"
        if proc.returncode != 0 or not out_dds.is_file():
            err = (proc.stderr or proc.stdout or "texconv failed").strip().splitlines()[-1]
            return False, 0, err

        w, h, mips, payload = read_bc7_dds(out_dds)
        new_tex = build_bc7_tex(hdr, w, h, mips, payload)
        if len(new_tex) >= len(data):
            return False, 0, "no size reduction"

        if backup_root:
            rel = tex_path.relative_to(penumbra_root)
            dst_bak = backup_root / rel
            dst_bak.parent.mkdir(parents=True, exist_ok=True)
            if not dst_bak.exists():
                shutil.copy2(tex_path, dst_bak)

        tmp_out = tex_path.with_suffix(".tex.xivtmp")
        tmp_out.write_bytes(new_tex)
        os.replace(tmp_out, tex_path)
        saved = estimate_vram_bytes(hdr.width, hdr.height, hdr.mip_count, hdr.fmt) - estimate_vram_bytes(
            w, h, mips, FMT_BC7
        )
        return True, max(0, saved), f"{hdr.width}x{hdr.height} BGRA8 -> {w}x{h} BC7"


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Safely optimize oversized uncompressed Penumbra .tex files to BC7."
    )
    parser.add_argument("penumbra_dir", help="Path to your Penumbra mod root folder")
    parser.add_argument("--apply", action="store_true", help="Convert eligible textures in-place (default is dry-run)")
    parser.add_argument("--backup", help="Backup folder for original .tex files before converting")
    parser.add_argument("--min-size", type=int, default=512, help="Minimum width/height to consider (default: 512)")
    parser.add_argument(
        "--max-res",
        type=int,
        default=0,
        help="Optional max resolution cap (e.g. 2048). Default 0 keeps original resolution.",
    )
    parser.add_argument("--texconv", help="Path to Microsoft DirectXTex texconv.exe")
    args = parser.parse_args()

    root = pathlib.Path(args.penumbra_dir).resolve()
    if not root.is_dir():
        print(f"ERROR: Directory not found: {root}", file=sys.stderr)
        return 1

    texconv = find_texconv(args.texconv) if args.apply else None
    if args.apply and not texconv:
        print(
            "ERROR: texconv.exe (Microsoft DirectXTex) not found in PATH or beside this script.\n"
            "Download texconv.exe from https://github.com/microsoft/DirectXTex/releases and place it\n"
            "next to penumbra_tex_optimizer.py (or pass --texconv <path>).",
            file=sys.stderr,
        )
        return 2

    total_files = 0
    already_compressed = 0
    skipped_sensitive = 0
    skipped_small_or_special = 0
    eligible: list[tuple[pathlib.Path, TexHeader, int]] = []
    mod_vram: collections.Counter[str] = collections.Counter()
    mod_savings: collections.Counter[str] = collections.Counter()

    for tex_path in root.rglob("*.tex"):
        total_files += 1
        try:
            with tex_path.open("rb") as f:
                hdr_bytes = f.read(HEADER_SIZE)
        except OSError:
            continue
        hdr = parse_tex_header(hdr_bytes)
        if not hdr:
            continue
        rel = tex_path.relative_to(root)
        mod_name = rel.parts[0] if len(rel.parts) > 1 else "(root)"
        vram = estimate_vram_bytes(hdr.width, hdr.height, hdr.mip_count, hdr.fmt)
        mod_vram[mod_name] += vram

        if hdr.fmt not in UNCOMPRESSED_TARGETS:
            already_compressed += 1
            continue
        if hdr.is_cube or hdr.is_3d or hdr.array_size > 1:
            skipped_small_or_special += 1
            continue
        if hdr.width < args.min_size or hdr.height < args.min_size or (hdr.width % 4) or (hdr.height % 4):
            skipped_small_or_special += 1
            continue
        if is_sensitive_texture(str(rel)):
            skipped_sensitive += 1
            continue

        target_w, target_h = hdr.width, hdr.height
        if args.max_res and (target_w > args.max_res or target_h > args.max_res):
            scale = min(args.max_res / target_w, args.max_res / target_h)
            target_w = max(4, (int(target_w * scale) // 4) * 4)
            target_h = max(4, (int(target_h * scale) // 4) * 4)
        new_vram = estimate_vram_bytes(target_w, target_h, hdr.mip_count, FMT_BC7)
        saved = max(0, vram - new_vram)
        eligible.append((tex_path, hdr, saved))
        mod_savings[mod_name] += saved

    total_vram_mb = sum(mod_vram.values()) / (1024 * 1024)
    est_save_mb = sum(s for _, _, s in eligible) / (1024 * 1024)

    print(f"\n=== Penumbra Texture Scan: {root} ===")
    print(f"  Total .tex files scanned   : {total_files}")
    print(f"  Already compressed (kept)  : {already_compressed}")
    print(f"  Skipped (normal/mask/UI)   : {skipped_sensitive}")
    print(f"  Skipped (small/cube/3D)    : {skipped_small_or_special}")
    print(f"  Eligible uncompressed BGRA : {len(eligible)}")
    print(f"  Total estimated mod VRAM   : {total_vram_mb:.1f} MB ({total_vram_mb / 1024:.2f} GB)")
    print(f"  Estimated BC7 VRAM savings : {est_save_mb:.1f} MB ({est_save_mb / 1024:.2f} GB)")

    if mod_savings:
        print("\nTop mods with uncompressed BGRA8 textures:")
        for mod, saved_bytes in mod_savings.most_common(15):
            print(f"  - {mod}: saves ~{saved_bytes / (1024 * 1024):.1f} MB VRAM")

    if not args.apply:
        print("\nDry-run complete. Re-run with --apply (and optionally --backup <folder>) to convert.")
        return 0

    backup_root = pathlib.Path(args.backup).resolve() if args.backup else None
    converted = 0
    failed = 0
    actual_saved = 0
    for tex_path, _, _ in eligible:
        ok, saved, note = convert_tex_to_bc7(tex_path, texconv, args.max_res or None, backup_root, root)
        if ok:
            converted += 1
            actual_saved += saved
            print(f"  [OK] {tex_path.relative_to(root)} ({note}, -{saved / (1024 * 1024):.1f} MB)")
        else:
            failed += 1
            print(f"  [SKIP] {tex_path.relative_to(root)}: {note}")

    print(
        f"\nDone: converted {converted}/{len(eligible)} textures "
        f"(failed/skipped: {failed}), saved ~{actual_saved / (1024 * 1024):.1f} MB VRAM."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
