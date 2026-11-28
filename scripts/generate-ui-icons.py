# 新增功能图标：按用户要求绘制原创透明贴图，非游戏原有资源。
# Extension icons: original transparent textures requested by the user, not extracted game assets.
# [GameCSS] settingsview.css:40-45 箭头使用米白、聚焦暖金；keyguide.css:96 的图标框为 27px。
# [GameCSS] settingsview.css:40-45 arrows use ivory and focused warm gold; keyguide.css:96 uses a 27px icon box.
# [GameCSS] cdcommon_font.css:6-45 阴影为 #181818；轮廓参考 cd_icon_option_button_l/r 的收尖笔触。
# [GameCSS] cdcommon_font.css:6-45 shadows use #181818; silhouettes reference the tapered cd_icon_option_button_l/r strokes.
from pathlib import Path
import io
import math
import random
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'build/python-tools'))
from PIL import Image, ImageDraw, ImageFont
import oxipng

CELL = 128
SCALE = 4
NAMES = ['back', 'forward', 'expand', 'collapse', 'folder', 'file', 'drive',
         'keyboard', 'shift', 'backspace', 'space', 'newline', 'clear', 'confirm', 'cancel', 'font']


def icon_mask(index):
    mask = Image.new('L', (CELL * SCALE, CELL * SCALE))
    draw = ImageDraw.Draw(mask)

    def polygon(points):
        draw.polygon([(round(x * SCALE), round(y * SCALE)) for x, y in points], fill=255)

    def outline(outer, holes):
        # 每个轮廓直接填充实心区域，内孔一次扣除，不使用任何分段描边。
        # Fill the entire outer contour and subtract its holes once, without any segmented strokes.
        polygon(outer)
        for hole in holes:
            draw.polygon([(round(x * SCALE), round(y * SCALE)) for x, y in hole], fill=0)

    if index < 4:
        polygon([(83, 16), (76, 36), (47, 64), (76, 92), (83, 112),
                 (30, 70), (28, 63), (32, 57)])
        if index == 1:
            mask = mask.transpose(Image.Transpose.FLIP_LEFT_RIGHT)
        elif index == 2:
            mask = mask.rotate(90)
        elif index == 3:
            mask = mask.rotate(270)
    elif index == 4:
        outline([(13, 31), (50, 31), (60, 41), (113, 41), (113, 99), (13, 99)],
                [[(20, 38), (47, 38), (57, 48), (106, 48), (106, 52), (20, 52)],
                 [(20, 59), (106, 59), (106, 92), (20, 92)]])
    elif index == 5:
        outline([(27, 16), (77, 16), (102, 41), (102, 110), (27, 110)],
                [[(34, 23), (72, 23), (72, 47), (95, 47), (95, 103), (34, 103)],
                 [(79, 28), (90, 40), (79, 40)]])
        polygon([(45, 63), (84, 63), (84, 69), (45, 69)])
        polygon([(45, 79), (84, 79), (84, 85), (45, 85)])
    elif index == 6:
        outline([(26, 28), (102, 28), (115, 78), (115, 102), (14, 102), (14, 78)],
                [[(32, 35), (96, 35), (106, 75), (22, 75)],
                 [(21, 82), (108, 82), (108, 95), (21, 95)]])
        polygon([(90, 88), (95, 83), (100, 88), (95, 93)])
    elif index == 7:
        outline([(9, 32), (119, 32), (119, 99), (9, 99)],
                [[(15, 38), (113, 38), (113, 93), (15, 93)]])
        for y in (49, 64):
            for x in range(28, 110, 16):
                polygon([(x - 4, y - 3), (x + 4, y - 3), (x + 4, y + 3), (x - 4, y + 3)])
        polygon([(37, 80), (93, 80), (93, 86), (37, 86)])
    elif index == 8:
        outline([(17, 66), (64, 14), (111, 66), (89, 66), (89, 112), (39, 112), (39, 66)],
                [[(33, 59), (64, 25), (95, 59), (82, 59), (82, 105), (46, 105), (46, 59)]])
    elif index == 9:
        outline([(7, 65), (37, 31), (117, 31), (117, 99), (37, 99)],
                [[(17, 65), (40, 38), (110, 38), (110, 92), (40, 92)]])
        polygon([(56, 51), (62, 45), (93, 79), (87, 85)])
        polygon([(56, 79), (87, 45), (93, 51), (62, 85)])
    elif index == 10:
        polygon([(14, 46), (22, 46), (22, 79), (106, 79), (106, 46), (114, 46), (114, 87), (14, 87)])
    elif index == 11:
        polygon([(100, 24), (109, 24), (109, 81), (33, 81), (53, 101), (47, 107),
                 (15, 76), (47, 44), (53, 50), (32, 71), (100, 71)])
    elif index == 12:
        outline([(19, 40), (44, 40), (44, 21), (84, 21), (84, 40), (110, 40), (110, 47),
                 (99, 47), (92, 111), (38, 111), (31, 47), (19, 47)],
                [[(51, 28), (77, 28), (77, 40), (51, 40)],
                 [(39, 47), (91, 47), (85, 104), (45, 104)]])
        polygon([(53, 57), (59, 57), (61, 94), (55, 94)])
        polygon([(71, 57), (77, 57), (75, 94), (69, 94)])
    elif index == 13:
        polygon([(16, 66), (27, 66), (49, 85), (101, 26), (113, 21), (54, 105), (46, 104)])
    elif index == 14:
        polygon([(25, 32), (33, 24), (65, 57), (96, 24), (104, 32), (73, 65),
                 (104, 98), (96, 106), (65, 73), (33, 106), (25, 98), (57, 65)])
    elif index == 15:
        # 用户要求原创字体图标：手绘大小写 Tt 衬线轮廓，不依赖已选字体；沿用上方游戏配色与材质溯源。
        # Requested original font icon: hand-drawn serif Tt contours independent of the selected font, using the game colors and materials cited above.
        polygon([(13, 25), (78, 25), (80, 46), (73, 46), (69, 33), (52, 33),
                 (52, 94), (64, 98), (64, 104), (28, 104), (28, 98), (40, 94),
                 (40, 33), (23, 33), (19, 46), (12, 46)])
        polygon([(91, 43), (101, 38), (101, 58), (117, 58), (117, 66), (101, 66),
                 (101, 91), (104, 97), (110, 97), (116, 92), (120, 97),
                 (111, 105), (100, 105), (91, 98), (91, 66), (80, 66), (80, 59), (91, 56)])

    mask = mask.resize((CELL, CELL), Image.Resampling.LANCZOS)
    return mask


# [GameCSS] settingsview.css:40-45 的 multiply 配色在离线生成时完成；噪点只调 RGB，不改变覆盖率。
# [GameCSS] settingsview.css:40-45 multiply tint is precomputed offline; grain changes RGB only and never coverage.
COLORS = [(246, 240, 240), (249, 213, 152), (81, 81, 81), (24, 24, 24)]


def textured_icon(index, color, shadow=False):
    mask = icon_mask(index)
    result = Image.new('RGBA', (CELL, CELL))
    rng = random.Random(7301 + index)
    px = result.load()
    for y in range(CELL):
        for x in range(CELL):
            fine = rng.uniform(0.78, 1.0)
            broad = 0.92 + 0.08 * math.sin(x * 0.42 + math.sin(y * 0.31) * 2.0)
            if rng.random() < 0.12:
                fine *= rng.uniform(0.60, 0.80)
            shade = 1.0 if shadow else fine * broad
            px[x, y] = (*[round(c * shade) for c in color], mask.getpixel((x, y)))
    return result


# 定向更新时保留其他图标的现有压缩像素，避免重写无关资源。
# A targeted update preserves existing compressed pixels for unrelated icons.
back_only = '--back-only' in sys.argv
font_only = '--font-only' in sys.argv
atlas_path = ROOT / 'src/resources/textures/cmm_function_icons.png'
atlas = Image.open(atlas_path).convert('RGBA') if back_only or font_only else Image.new('RGBA', (CELL * 16, CELL * 4))
for variant, color in enumerate(COLORS):
    for i in range(len(NAMES)):
        if (back_only and i != 0) or (font_only and i != 15):
            continue
        atlas.paste(textured_icon(i, color, variant == 3), (variant * 512 + (i % 4) * CELL, (i // 4) * CELL))
# 无损压缩维持资源体积预算，编码后核对全部像素，透明区 RGB 也保持一致。
# Lossless compression keeps the resource size budget; verify every pixel after encoding, including RGB under transparency.
encoded = io.BytesIO()
atlas.save(encoded, format='PNG', optimize=True)
packed = oxipng.optimize_from_memory(encoded.getvalue(), level=4, optimize_alpha=False)
assert Image.open(io.BytesIO(packed)).convert('RGBA').tobytes() == atlas.tobytes()
atlas_path.write_bytes(packed)

# 预览展示实际 16px 折叠、27px 功能图标及放大轮廓，全部取自最终图集。
# Preview shows actual 16px folds, 27px function icons and magnified contours, all sampled from the final atlas.
preview = Image.new('RGBA', (960, 780), '#171717')
d = ImageDraw.Draw(preview)
font = ImageFont.truetype('C:/Windows/Fonts/segoeui.ttf', 17)
for i, name in enumerate(NAMES):
    x, y = 28 + (i % 5) * 190, 22 + (i // 5) * 190
    actual = 16 if i in (1, 2) else 27
    for size, variant, dx, dy in [(64, 0, 44, 8), (actual, 0, 43, 91), (actual, 1, 84, 91)]:
        sx, sy = variant * 512 + (i % 4) * CELL, (i // 4) * CELL
        icon = atlas.crop((sx, sy, sx + CELL, sy + CELL))
        if i < 4:
            icon = icon.crop((16, 16, 112, 112))
        preview.alpha_composite(icon.resize((size, size), Image.Resampling.LANCZOS), (x + dx, y + dy))
    d.text((x + 23, y + 135), name + ' ' + str(actual) + 'px', fill='#acacac', font=font)
preview.convert('RGB').save(ROOT / 'build/function-icons-preview-v5.png')
