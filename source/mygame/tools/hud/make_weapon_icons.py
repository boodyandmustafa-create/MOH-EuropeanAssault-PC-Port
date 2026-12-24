"""Builds mods/recomp/hud/weapon_icons.png: the pictures of the guns shown under the "Press [X] to pick up ..." prompt (src/weapon_icon.c).

Grid of 4 columns x 7 rows, every cell 256 x 96 px, every gun with its barrel to the LEFT. The cell ORDER must match enum WC_* in src/weapon_icon.c:
MP40, Thompson, StG44, Kar98k, M1 Garand, Gewehr 43, BAR, Mosin, Enfield, PPSh, MG42, Shotgun, Sten, MP28, Colt 45, Webley, Luger,
stick grenade, frag grenade, British grenade, Bazooka, Gewehr 43 scoped, Mosin PU scoped, Enfield scoped, M1 Garand scoped.
All the pictures are the user's (tools\\hud\\weapon_refs\\*.png and his Airborne folder); a picture with an opaque (white) background gets it cut out.
To use your own art instead: keep the same grid and cell size and replace mods/recomp/hud/weapon_icons.png.

usage: python make_weapon_icons.py [out.png]
"""
import sys, os
import numpy as np
from PIL import Image, ImageFilter

CW, CH, COLS, ROWS = 256, 96, 4, 7

HERE = os.path.dirname(os.path.abspath(__file__))
REFS = os.path.join(HERE, 'weapon_refs')
AIRBORNE = os.environ.get('WPN_REF_DIR', r'C:\Users\you\Downloads\weapon profiles from Airborne and more-20261209T211109Z-1-001\weapon profiles from Airborne and more')

# cell -> (folder, file, flip). flip = the picture has its barrel on the RIGHT, so it is mirrored (the cells face left).
A, W = AIRBORNE, REFS
SOURCES = [
    (A, 'amp40_color_side_01.png', True),        # 0  MP40
    (A, 'aUI_TX_WS_Thompson.png', False),        # 1  Thompson
    (A, 'aUI_Weapons.UI_TX_WS_STG44.png', False),  # 2  StG44
    (A, 'aUI_TX_WS_K98K.png', False),            # 3  Kar98k
    (A, 'aUI_TX_WS_Garand.png', False),          # 4  M1 Garand
    (A, 'aUI_TX_WS_G43_Rifle.png', False),       # 5  Gewehr 43
    (A, 'aUI_TX_WS_M1918BAR.png', False),        # 6  BAR
    (W, 'mosin.png', True),                      # 7  Mosin-Nagant 91/30
    (W, 'enfield.png', True),                    # 8  Lee-Enfield
    (W, 'ppsh.png', True),                       # 9  PPSh-41
    (W, 'mg42.png', False),                      # 10 MG42
    (A, 'aUI_TX_WS_M12Shotgun.png', False),      # 11 Shotgun
    (W, 'sten.png', True),                       # 12 Sten
    (W, 'mp28.png', True),                       # 13 MP28
    (A, 'aUI_TX_WS_M1911A1Pistol.png', False),   # 14 Colt 45
    (W, 'webley.png', True),                     # 15 Webley
    (W, 'luger.png', False),                     # 16 Luger
    (A, 'aUI_TX_WS_StickGrenade.png', False),    # 17 stick grenade
    (A, 'aUI_TX_WS_Frag.png', False),            # 18 frag grenade
    (W, 'mills.png', False),                     # 19 British (Mills) grenade
    (W, 'bazooka.png', True),                    # 20 Bazooka
    (A, 'aUI_TX_WS_G43_Rifle_MP.png', False),    # 21 Gewehr 43 scoped
    (W, 'mosin_pu.png', True),                   # 22 Mosin PU scoped
    (W, 'enfield_scoped.png', True),             # 23 Lee-Enfield scoped
    (W, 'garand_scoped.png', True),              # 24 M1 Garand scoped
]


def cut_background(im):
    """a picture on an opaque white background -> transparent background (white connected to the border + enclosed pure white)"""
    a = np.asarray(im.convert('RGBA')).copy()
    mn = a[:, :, :3].min(axis=2)
    cand = mn >= 232
    bg = np.zeros(cand.shape, bool)
    bg[0, :] = cand[0, :]; bg[-1, :] = cand[-1, :]; bg[:, 0] = cand[:, 0]; bg[:, -1] = cand[:, -1]
    while True:
        g = bg.copy()
        g[1:, :] |= bg[:-1, :]; g[:-1, :] |= bg[1:, :]; g[:, 1:] |= bg[:, :-1]; g[:, :-1] |= bg[:, 1:]
        g &= cand
        if (g == bg).all():
            break
        bg = g
    bg |= mn >= 250
    alpha = Image.fromarray(np.where(bg, 0, 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(0.7))
    out = Image.fromarray(a)
    out.putalpha(alpha)
    return out


def load_ref(folder, name, flip):
    """a picture fitted into one cell (alpha bbox, aspect kept, a 4 px margin), facing left"""
    im = Image.open(os.path.join(folder, name)).convert('RGBA')
    if im.getchannel('A').getextrema()[0] == 255:
        im = cut_background(im)
    bb = im.getchannel('A').point(lambda v: 255 if v > 24 else 0).getbbox()
    im = im.crop(bb)
    if flip:
        im = im.transpose(Image.FLIP_LEFT_RIGHT)
    k = min((CW - 8) / im.width, (CH - 8) / im.height)
    im = im.resize((max(1, round(im.width * k)), max(1, round(im.height * k))), Image.LANCZOS)
    cell = Image.new('RGBA', (CW, CH), (0, 0, 0, 0))
    cell.paste(im, ((CW - im.width) // 2, (CH - im.height) // 2), im)
    return cell


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, '..', '..', 'mods', 'hud', 'weapon_icons.png')
    atlas = Image.new('RGBA', (CW * COLS, CH * ROWS), (0, 0, 0, 0))
    for i, (folder, name, flip) in enumerate(SOURCES):
        atlas.paste(load_ref(folder, name, flip), ((i % COLS) * CW, (i // COLS) * CH))
    atlas.save(path)
    print('wrote', path, atlas.size, len(SOURCES), 'guns')


if __name__ == '__main__':
    main()
