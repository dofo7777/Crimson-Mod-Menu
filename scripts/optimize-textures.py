# 对资源脚本引用的 PNG 做无损压缩，逐像素校验通过且体积变小时才替换文件。
# Losslessly compress PNGs referenced by the resource script; replace only smaller, pixel-identical files.
import argparse
import io
import os
from pathlib import Path
import re
import tempfile

import oxipng
from PIL import Image


ROOT = Path(__file__).resolve().parents[1]


def pixels(data):
    with Image.open(io.BytesIO(data)) as image:
        if image.format != "PNG" or getattr(image, "n_frames", 1) != 1:
            raise ValueError("Expected a single-frame PNG texture")
        return image.size, image.convert("RGBA").tobytes()


def main():
    parser = argparse.ArgumentParser(description="Compress embedded textures without changing dimensions or pixels")
    parser.add_argument("--level", type=int, choices=range(7), default=6)
    parser.add_argument("--zopfli", action="store_true", help="Use slower Zopfli compression for release assets")
    parser.add_argument("--dry-run", action="store_true", help="Report savings without replacing files")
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
                os.replace(temporary, path)
            finally:
                if temporary is not None:
                    temporary.unlink(missing_ok=True)
        before += len(original)
        after += len(candidate)
        print(f"{path.name}: {len(original):,} -> {len(candidate):,} bytes", flush=True)
    print(f"{'Preview' if args.dry_run else 'Total'}: {before:,} -> {after:,} bytes ({(1 - after / before):.1%} smaller)")


if __name__ == "__main__":
    main()
