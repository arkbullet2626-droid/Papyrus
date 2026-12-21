# Draws the setup wizard's pictures: the side panel, and the rounded buttons and switch cards (installer/art/ui).
# Run from the repo root after changing a colour, a font or a label:  python3 installer/art/make_art.py
# Needs Pillow. The results are committed, so building Papyrus does not need this.
import glob, os
from PIL import Image, ImageDraw, ImageFont
OUT = 'installer/art/'; UI = OUT + 'ui/'; F = 'app/Assets/Fonts/static/'
logo = Image.open('assets/papyrus-logo.png').convert('RGBA')
os.makedirs(UI, exist_ok=True)
for f in glob.glob(UI + '*.png'): os.remove(f)

def rgb(h): return tuple(int(h[i:i+2], 16) for i in (1, 3, 5))
THEMES = {
    'dark':  dict(bg='#111214', btn='#26282D', edge='#383B42', ink='#F0F0F0', main='#A6D0C1', mainink='#10201A',
                  card='#1A1C20', sub='#A3A6AC', off='#3A3D44', knob='#F4F4F4', chip='#22322D', accent='#A6D0C1'),
    'light': dict(bg='#F5F5F3', btn='#FFFFFF', edge='#D6D6D1', ink='#1A1B1D', main='#5C8F7D', mainink='#FFFFFF',
                  card='#FFFFFF', sub='#666A70', off='#C9CAC6', knob='#FFFFFF', chip='#E3EFEA', accent='#4F8471'),
}
SCALES = (100, 115, 130, 150, 175, 200, 225, 250, 300, 350)     # percent; the script picks the closest one
Q = 4                                                          # draw 4x bigger, then shrink: smooth edges

def font(name, px): return ImageFont.truetype(F + name, max(1, round(px)))
def save(im, w, h, name): im.resize((w, h), Image.LANCZOS).save(UI + name, optimize=True)

def button(t, theme, pct, name, label, main, bw, bh):
    w, h = round(bw * pct / 100), round(bh * pct / 100); W, H = w * Q, h * Q; k = pct / 100 * Q
    im = Image.new('RGB', (W, H), rgb(t['bg'])); d = ImageDraw.Draw(im)
    d.rounded_rectangle((0, 0, W - 1, H - 1), H / 2, fill=rgb(t['main'] if main else t['btn']),
                        outline=None if main else rgb(t['edge']), width=round(1.2 * k))
    d.text((W / 2, H / 2), label, font=font('Fredoka-SemiBold.ttf', 14.5 * k), fill=rgb(t['mainink'] if main else t['ink']), anchor='mm')
    save(im, w, h, f'{theme}-{pct}-{name}.png')

def card(t, theme, pct, name, title, sub, on, icon):
    w, h = round(290 * pct / 100), round(58 * pct / 100); W, H = w * Q, h * Q; k = pct / 100 * Q
    im = Image.new('RGB', (W, H), rgb(t['bg'])); d = ImageDraw.Draw(im)
    d.rounded_rectangle((0, 0, W - 1, H - 1), 20 * k, fill=rgb(t['card']), outline=rgb(t['accent'] if on else t['edge']), width=round(1.4 * k))
    def box(x0, y0, x1, y1, r, **a): d.rounded_rectangle((x0 * k, y0 * k, x1 * k, y1 * k), r * k, **a)
    box(11, 11, 47, 47, 13, fill=rgb(t['chip']))
    ac = rgb(t['accent'])
    if icon == 'desktop':                                      # a little monitor on its stand
        box(19, 19.5, 39, 33.5, 3.5, outline=ac, width=round(2 * k)); box(27.8, 33, 30.2, 37, 0.5, fill=ac); box(23.5, 36.2, 34.5, 38.6, 1.2, fill=ac)
    else:                                                      # play
        d.polygon([(25 * k, 21 * k), (25 * k, 37 * k), (38 * k, 29 * k)], fill=ac)
        d.line([(25 * k, 21 * k), (25 * k, 37 * k), (38 * k, 29 * k), (25 * k, 21 * k), (25 * k, 37 * k)], fill=ac, width=round(3 * k), joint='curve')
    d.text((57 * k, 21.5 * k), title, font=font('Fredoka-SemiBold.ttf', 14 * k), fill=rgb(t['ink']), anchor='lm')
    d.text((57 * k, 38.5 * k), sub, font=font('Nunito-Regular.ttf', 11 * k), fill=rgb(t['sub']), anchor='lm')
    box(237, 17.5, 278, 40.5, 11.5, fill=rgb(t['main'] if on else t['off']))
    cx = 266.5 if on else 248.5
    d.ellipse(((cx - 8.5) * k, (29 - 8.5) * k, (cx + 8.5) * k, (29 + 8.5) * k), fill=rgb(t['mainink'] if on and theme == 'dark' else t['knob']))
    save(im, w, h, f'{theme}-{pct}-{name}-{"on" if on else "off"}.png')

for theme, t in THEMES.items():
    for pct in SCALES:
        for name, label, main in (('back', 'Back', 0), ('next', 'Next', 1), ('install', 'Install', 1), ('finish', 'Finish', 1), ('cancel', 'Cancel', 0)):
            button(t, theme, pct, name, label, main, 106, 38)
        button(t, theme, pct, 'browse', 'Browse', 0, 86, 30)
        for on in (False, True):
            card(t, theme, pct, 'desktop', 'Create a desktop shortcut', 'Open Papyrus from your desktop', on, 'desktop')
            card(t, theme, pct, 'launch', 'Open Papyrus now', 'Starts when you click Finish', on, 'play')

# the side panel on the first and last page
for w in (164, 205, 246, 328, 410):
    k = w / 164; h = round(367 * k)
    im = Image.new('RGBA', (w, h)); d = ImageDraw.Draw(im)
    top, bot = rgb('#17181B'), rgb('#0D0E10')
    for y in range(h):
        d.line([(0, y), (w, y)], fill=tuple(int(a + (b - a) * y / (h - 1)) for a, b in zip(top, bot)) + (255,))
    L = int(92 * k); cy = int(112 * k)
    im.alpha_composite(logo.resize((L, L), Image.LANCZOS), ((w - L) // 2, cy - L // 2))
    d.text((w / 2, cy + L / 2 + 31 * k), 'Papyrus', font=font('Fredoka-SemiBold.ttf', 25 * k), fill=rgb('#EDEDED'), anchor='mm')
    d.text((w / 2, cy + L / 2 + 54 * k), 'Instant replay for your games', font=font('Nunito-Regular.ttf', 9.5 * k), fill=rgb('#9B9EA4'), anchor='mm')
    d.text((w / 2, h - 18 * k), 'Opifex Studios', font=font('Nunito-Regular.ttf', 9.5 * k), fill=rgb('#6A6D72'), anchor='mm')
    im.convert('RGB').save(f'{OUT}panel-{w}.png')
