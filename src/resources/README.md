# 内嵌图片与发布体积

全部 17 张纹理以无损 PNG 内嵌到 `CrimsonModMenu.asi`，游戏运行时使用系统 WIC 解码，无需额外图片解码库。资源清单以 `cmm_resources.rc` 的 RCDATA 声明为准，CMake 会自动追踪其中的每一张图片。

4 张原 DDS 图集已按 Windows WIC 的实际解码结果转换为 PNG。保留每张图片的原始宽高、完整 RGB 和 alpha，包括完全透明像素的 RGB，以及 `material_noise_common` 的全部四个通道。压缩仅优化 PNG 编码，不缩放、不量化、不重排图集。

更新或重新生成图片后，在仓库根目录执行：

```powershell
python -m venv build/texture-tools
build/texture-tools/Scripts/python.exe -m pip install -r scripts/requirements-textures.txt
build/texture-tools/Scripts/python.exe scripts/optimize-textures.py
./scripts/build.ps1
```

压缩工具只在逐像素验证通过且文件更小时原子替换资源。`--dry-run` 只预览结果；`--zopfli` 使用更慢的压缩器进一步尝试减小体积。工具保留 PNG 元数据，并禁用会改写透明像素 RGB 的优化。普通构建直接使用已提交的压缩图片，不需要安装这些 Python 依赖。

`TestEmbeddedTextureIntegrity` 使用 WIC 检查全部资源的尺寸及完整 BGRA 像素指纹，并限制图片负载小于 8 MiB。指纹基准来自压缩前的原始资源。仅压缩时不得更新基准；有意重绘图片时，应先审阅视觉变化，再更新对应资源的尺寸和 FNV-1a 64 位指纹。
