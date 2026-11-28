# 关于页图标：以游戏原始 Alpha 轮廓生成矢量纹章，再使用 Ahplla 的拼图遮罩合成。
# About icon: vectorize the game's original alpha silhouette and compose it with Ahplla's puzzle mask.
from pathlib import Path
import argparse
import hashlib
import io
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'build/python-tools'))
from PIL import Image
import resvg_py

ICONS = ROOT / 'src/resources/icons'
SVG_NS = 'http://www.w3.org/2000/svg'
ET.register_namespace('', SVG_NS)


def paths(svg):
    return list(ET.fromstring(svg).iter(f'{{{SVG_NS}}}path'))


def trace_emblem(source):
    import vtracer
    # [GameXML] cd_image_playguideimage.xml:283 cd_playguideimage_Setting_Logo 指向该 1024×1024 DDS。
    # [GameXML] cd_image_playguideimage.xml:283 cd_playguideimage_Setting_Logo references this 1024x1024 DDS.
    # [GameCSS] subsettingsview.css:59-60 .setting-hdrimage-peakLuminance 使用同一徽记的 256px 版本。
    # [GameCSS] subsettingsview.css:59-60 .setting-hdrimage-peakLuminance uses the 256px version of the same emblem.
    with Image.open(source) as image:
        if image.size != (1024, 1024):
            raise ValueError('Expected the original 1024x1024 setting logo DDS')
        alpha = image.convert('RGBA').getchannel('A')
    # 去除 RGB 材质，仅描摹 50% Alpha 等值线；保留孔洞与游戏纹章方向。
    # Discard RGB material shading and trace only the 50% alpha contour, preserving holes and orientation.
    binary = alpha.point(lambda a: 0 if a >= 128 else 255).convert('RGB')
    buffer = io.BytesIO()
    binary.save(buffer, format='PNG')
    traced = vtracer.convert_raw_image_to_svg(
        buffer.getvalue(), img_format='png', colormode='binary', mode='spline',
        filter_speckle=4, corner_threshold=60, length_threshold=4.0,
        splice_threshold=45, path_precision=2)
    content = '\n'.join(ET.tostring(path, encoding='unicode') for path in paths(traced))
    digest = hashlib.sha256(source.read_bytes()).hexdigest()
    (ICONS / 'crimson_desert_emblem.svg').write_text(
        '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1024 1024" width="1024" height="1024">\n'
        '  <title>Crimson Desert setting emblem</title>\n'
        '  <!-- [GameXML] cd_image_playguideimage.xml:283：游戏设置徽记的 Alpha 轮廓，保留全部内孔。\n'
        '       [GameXML] cd_image_playguideimage.xml:283: alpha contour of the game setting emblem, preserving its holes. -->\n'
        f'  <metadata>ui/texture/image/playguideimage/cd_playguideimage_setting_logo.dds; SHA256={digest}</metadata>\n'
        + content + '\n</svg>\n', encoding='utf-8')


def compose():
    mask_paths = paths((ICONS / 'cmm_puzzle_mask.svg').read_text(encoding='utf-8'))
    for path in mask_paths:
        path.attrib.pop('id', None)
        path.attrib.pop('fill', None)
    mask = '\n'.join(ET.tostring(path, encoding='unicode') for path in mask_paths)
    emblem_paths = paths((ICONS / 'crimson_desert_emblem.svg').read_text(encoding='utf-8'))
    for path in emblem_paths:
        path.attrib.pop('fill', None)
    emblem = '\n'.join(ET.tostring(path, encoding='unicode') for path in emblem_paths)
    # [UserArt] 897px 画布与拼图轮廓来自 Ahplla 图标，纹章保持等比缩放。
    # [UserArt] The 897px canvas and puzzle silhouette come from Ahplla's icon; the emblem scales uniformly.
    # [GameCSS] cdcommon_font.css:12 .font-text-main-yellow 为 #ffd292，与 UiTheme::Yellow() 一致。
    # [GameCSS] cdcommon_font.css:12 .font-text-main-yellow is #ffd292, matching UiTheme::Yellow().
    # [GameCSS] cdcommon.css:122 .common-color-yellow-02 为 #a98552；白色轮廓乘该颜色得到平面深黄色。
    # [GameCSS] cdcommon.css:122 .common-color-yellow-02 is #a98552; multiplying the white contour yields flat dark yellow.
    # [GameCSS] cdcommon.css:9 #MainMenuDimmed 的 mask-image 为遮罩合成参考；拼图形状由用户指定。
    # [GameCSS] cdcommon.css:9 #MainMenuDimmed mask-image references mask composition; the puzzle silhouette is user-directed.
    svg = ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 897 897" width="897" height="897">\n'
           '  <title>Crimson Mod Menu icon by Ahplla</title>\n'
           '  <desc>Ahplla 绘制的 Crimson Mod Menu 图标，使用游戏纹章与重绘拼图遮罩。\n'
           'Crimson Mod Menu icon by Ahplla, using the game emblem and a redrawn puzzle mask.</desc>\n'
           '  <!-- [GameXML] cd_image_playguideimage.xml:283：游戏纹章轮廓；[UserArt] Ahplla 提供拼图设计。\n'
           '       [GameXML] cd_image_playguideimage.xml:283: game emblem contour; [UserArt] puzzle design by Ahplla. -->\n'
           '  <!-- [GameCSS] cdcommon_font.css:12 .font-text-main-yellow #ffd292；cdcommon.css:122 .common-color-yellow-02 #a98552：用户指定使用游戏黄色。\n'
           '       [GameCSS] cdcommon_font.css:12 .font-text-main-yellow #ffd292; cdcommon.css:122 .common-color-yellow-02 #a98552: game yellows requested by the user. -->\n'
           '  <defs><clipPath id="puzzle-mask" clipPathUnits="userSpaceOnUse">\n'
           + mask + '\n  </clipPath></defs>\n'
           '  <g clip-path="url(#puzzle-mask)">\n'
           '    <rect width="897" height="897" fill="#ffd292"/>\n'
           '    <g fill="#a98552" transform="translate(126 140) scale(0.64)">\n'
           + emblem + '\n    </g>\n  </g>\n</svg>\n')
    (ICONS / 'cmm_mod_menu.svg').write_text(svg, encoding='utf-8')
    # 编译时嵌入透明 PNG，运行时复用 D2D 位图缓存；SVG 是可独立编辑的矢量源。
    # Embed the transparent PNG at build time and reuse the D2D bitmap cache at runtime; SVG remains the editable vector source.
    png = resvg_py.svg_to_bytes(svg_string=svg, width=2048, height=2048, skip_system_fonts=True)
    with Image.open(io.BytesIO(png)) as image:
        image.resize((1024, 1024), Image.Resampling.LANCZOS).save(
            ROOT / 'src/resources/textures/cmm_mod_menu.png', optimize=True)
    print('Generated cmm_mod_menu.svg and textures/cmm_mod_menu.png')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--game-logo', type=Path, help='Optional original setting-logo DDS to retrace')
    args = parser.parse_args()
    if args.game_logo:
        trace_emblem(args.game_logo)
    compose()
