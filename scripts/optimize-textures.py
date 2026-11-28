# 对内嵌 PNG 做无损压缩，或按显式选项轻度压缩 RGB；验证尺寸与通道后才替换更小的文件。
# Compress embedded PNGs losslessly or mildly reduce RGB on explicit request; validate dimensions and channels before replacing smaller files.
import argparse
import io
import os
from pathlib import Path
import re
import struct
import tempfile

import oxipng
from PIL import Image, ImageChops


ROOT = Path(__file__).resolve().parents[1]


def metadata(data):
    # 色彩与物理尺寸元数据独立于调色板；重新编码 RGBA 时保留这些原始数据块。
    # Color and physical-size metadata are independent of palettes; preserve these original chunks when re-encoding RGBA.
    keep = {b"cHRM", b"gAMA", b"iCCP", b"sRGB", b"pHYs", b"iTXt", b"tEXt", b"zTXt", b"tIME", b"eXIf", b"cICP"}
    chunks = []
    offset = 8
    while offset < len(data):
        size = struct.unpack_from(">I", data, offset)[0]
        name = data[offset + 4:offset + 8]
        if name in keep:
            chunks.append((name, data[offset + 8:offset + 8 + size]))
        offset += size + 12
    return sorted(chunks)


def mild_png(data, name, options):
    if data[24] > 8:
        raise ValueError(f"Mild RGB compression requires an 8-bit source: {name}")
    with Image.open(io.BytesIO(data)) as image:
        original = image.convert("RGBA")
    # 用户要求的轻度压缩：6 位 RGB 最近值映射，最大误差 2 个色阶，重复运行不累积误差。
    # User-requested mild compression: map RGB to the nearest 6-bit value with at most 2 levels of error and no cumulative drift.
    lookup = [round(round(value * 63 / 255) * 255 / 63) for value in range(256)]
    channels = list(original.split())
    for index in range(3):
        # [GameMaterial] uimaterialparameters.xml:2 _noiseTex；[GameCSS] gamecommon.css:958-959：保留材质采样的绿色通道。
        # [GameMaterial] uimaterialparameters.xml:2 _noiseTex; [GameCSS] gamecommon.css:958-959: preserve the green channel sampled by the material.
        if name != "material_noise_common.png" or index != 1:
            channels[index] = channels[index].point(lookup)
    # [GameCSS] itemlist.css:37,40 与 tabbar.css:77,80 的遮罩及 multiply 使用原始 alpha，不做透明度量化。
    # [GameCSS] itemlist.css:37,40 and tabbar.css:77,80 masks and multiply retain original alpha without transparency quantization.
    reduced = Image.merge("RGBA", channels)
    raw = oxipng.RawImage(reduced.tobytes(), *reduced.size, color_type=oxipng.ColorType.rgba())
    for chunk, payload in metadata(data):
        raw.add_png_chunk(chunk, payload)
    candidate = raw.create_optimized_png(**options)
    with Image.open(io.BytesIO(candidate)) as image:
        decoded = image.convert("RGBA")
    if decoded.size != original.size:
        raise ValueError(f"Dimensions changed: {name}")
    extrema = ImageChops.difference(original, decoded).getextrema()
    if any(maximum > 2 for minimum, maximum in extrema[:3]) or extrema[3] != (0, 0):
        raise ValueError(f"RGB error exceeded 2 or alpha changed: {name}")
    if name == "material_noise_common.png" and extrema[1] != (0, 0):
        raise ValueError("Material noise green channel changed")
    if metadata(data) != metadata(candidate):
        raise ValueError(f"Color or physical-size metadata changed: {name}")
    return candidate


def pixels(data):
    with Image.open(io.BytesIO(data)) as image:
        if image.format != "PNG" or getattr(image, "n_frames", 1) != 1:
            raise ValueError("Expected a single-frame PNG texture")
        return image.size, image.convert("RGBA").tobytes()


def main():
    parser = argparse.ArgumentParser(description="Compress embedded textures without changing dimensions")
    parser.add_argument("--level", type=int, choices=range(7), default=6)
    parser.add_argument("--zopfli", action="store_true", help="Use slower Zopfli compression for release assets")
    parser.add_argument("--dry-run", action="store_true", help="Report savings without replacing files")
    parser.add_argument("--mild", action="store_true", help="Allow RGB errors up to 2 levels; preserve alpha and material noise green")
    args = parser.parse_args()
    resource_dir = ROOT / "src" / "resources"
    script = (resource_dir / "cmm_resources.rc").read_text(encoding="utf-8")
    paths = list(dict.fromkeys(re.findall(r'^\s*\w+\s+RCDATA\s+"([^"]+)"', script, re.MULTILINE)))
    if not paths:
        raise ValueError("No embedded textures found")
    before = after = 0
    for relative in paths:
        path = resource_dir / relative
        if path.suffix.lower() != ".png":
            raise ValueError(f"Convert {path.name} to lossless PNG with Windows WIC before optimizing")
        original = path.read_bytes()
        # 保留完全透明像素的 RGB、完整 alpha、色彩元数据和原始位深，不做量化或缩放。
        # Preserve RGB under full transparency, full alpha, color metadata and bit depth; never quantize or resize.
        options = dict(level=args.level, optimize_alpha=False, scale_16=False, strip=oxipng.StripChunks.none())
        if args.zopfli:
            options["deflate"] = oxipng.Deflaters.zopfli(15)
        candidate = oxipng.optimize_from_memory(original, **options)
        if pixels(original) != pixels(candidate):
            raise ValueError(f"Dimensions or RGBA pixels changed: {path.name}")
        # 小于 16 KiB 的图片保持原像素；轻度压缩至少节省 1 KiB 且超过 1% 才采用。
        # Keep pixels unchanged below 16 KiB; accept mild compression only if it saves at least 1 KiB and more than 1%.
        mild_used = False
        if args.mild and len(original) >= 16 * 1024:
            mild = mild_png(original, path.name, options)
            if len(candidate) - len(mild) >= max(1024, len(candidate) * 0.01):
                candidate = mild
                mild_used = True
        if len(candidate) >= len(original):
            candidate = original
        elif not args.dry_run:
            # 在同一目录写临时文件后原子替换，压缩或验证失败不会破坏源文件。
            # Write beside the source and replace atomically so compression or validation failures cannot damage it.
            temporary = None
            try:
                with tempfile.NamedTemporaryFile(dir=path.parent, suffix=".tmp", delete=False) as output:
                    temporary = Path(output.name)
                    output.write(candidate)
                # 图片可能由另一个编辑任务重新生成；发现变化时停止，避免覆盖新版素材。
                # Another editing task may regenerate an image; stop on a change to avoid overwriting newer artwork.
                if path.read_bytes() != original:
                    raise ValueError(f"Source changed during compression; rerun for the new image: {path.name}")
                os.replace(temporary, path)
            finally:
                if temporary is not None:
                    temporary.unlink(missing_ok=True)
        before += len(original)
        after += len(candidate)
        detail = " (RGB error <= 2; alpha unchanged)" if mild_used else ""
        print(f"{path.name}: {len(original):,} -> {len(candidate):,} bytes{detail}", flush=True)
    print(f"{'Preview' if args.dry_run else 'Total'}: {before:,} -> {after:,} bytes ({(1 - after / before):.1%} smaller)")


if __name__ == "__main__":
    main()
