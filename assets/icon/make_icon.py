# Draws the Zebes icon (original artwork, no game assets): python make_icon.py <out_dir> <preview.png>
import math, random, sys
from PIL import Image, ImageDraw, ImageFilter, ImageChops
out = sys.argv[1]
S = 2048  # supersampled master
random.seed(7)
img = Image.new('RGBA', (S, S), (0, 0, 0, 0))

# Rounded-square tile with a vertical gradient.
tile = Image.new('RGBA', (S, S))
td = ImageDraw.Draw(tile)
for y in range(S):
    t = y / S
    td.line([(0, y), (S, y)], fill=(int(10 + 8 * t), int(20 + 16 * t), int(34 + 22 * t), 255))
mask = Image.new('L', (S, S), 0)
ImageDraw.Draw(mask).rounded_rectangle([40, 40, S - 40, S - 40], radius=420, fill=255)
img.paste(tile, (0, 0), mask)

cx, cy, R = S // 2, S // 2 + 30, 560

# Planet: lit from the upper left, dark rock with warm highlights.
planet = Image.new('RGBA', (S, S), (0, 0, 0, 0))
px = planet.load()
lx, ly, lz = -0.55, -0.6, 0.58
ln = math.sqrt(lx * lx + ly * ly + lz * lz); lx, ly, lz = lx / ln, ly / ln, lz / ln
for y in range(cy - R, cy + R):
    for x in range(cx - R, cx + R):
        dx, dy = (x - cx) / R, (y - cy) / R
        d2 = dx * dx + dy * dy
        if d2 > 1: continue
        dz = math.sqrt(1 - d2)
        lam = max(0.0, dx * lx + dy * ly + dz * lz)
        n = 0.5 + 0.5 * math.sin(dx * 9.1 + math.sin(dy * 7.3) * 1.7) * math.cos(dy * 6.2 - dx * 3.1)
        b = 0.12 + 0.88 * lam
        r = (70 + 90 * n) * b + 10
        g = (38 + 45 * n) * b + 6
        bl = (30 + 25 * n) * b + 12
        rim = max(0.0, 1 - dz) ** 3
        px[x, y] = (min(255, int(r + 40 * rim)), min(255, int(g + 90 * rim)), min(255, int(bl + 130 * rim)), 255)

# Craters.
cd = ImageDraw.Draw(planet)
for _ in range(14):
    a = random.uniform(0, 2 * math.pi); rr = random.uniform(0, 0.8) * R
    x, y = cx + rr * math.cos(a), cy + rr * math.sin(a); s = random.uniform(22, 70)
    cd.ellipse([x - s, y - s, x + s, y + s], fill=(25, 14, 12, 110))
    cd.arc([x - s, y - s, x + s, y + s], 200, 20, fill=(150, 95, 70, 120), width=6)

# Lava fissures: jagged polylines with an orange glow.
lava = Image.new('RGBA', (S, S), (0, 0, 0, 0))
ld = ImageDraw.Draw(lava)
def crack(x, y, ang, length, width, depth):
    pts = [(x, y)]
    for _ in range(int(length / 40)):
        ang += random.uniform(-0.45, 0.45)
        x += 40 * math.cos(ang); y += 40 * math.sin(ang)
        pts.append((x, y))
        if depth < 2 and random.random() < 0.12:
            crack(x, y, ang + random.choice([-1, 1]) * random.uniform(0.6, 1.1), length * 0.45, width * 0.6, depth + 1)
    ld.line(pts, fill=(255, 120, 30, 255), width=int(width), joint='curve')
for start in [(-0.55, 0.15, 0.2), (-0.2, -0.5, 1.1), (0.1, 0.35, -0.4), (0.35, -0.15, 2.3)]:
    crack(cx + start[0] * R, cy + start[1] * R, start[2], R * 1.1, 16, 0)
pm = planet.split()[3]
lava.putalpha(ImageChops.multiply(lava.split()[3], pm))
glow = lava.filter(ImageFilter.GaussianBlur(28))
core = lava.copy(); core_px = core.load()
planet = Image.alpha_composite(planet, glow)
planet = Image.alpha_composite(planet, glow)
planet = Image.alpha_composite(planet, lava)
# Hot yellow centre line.
hot = lava.filter(ImageFilter.MinFilter(5))
hot_y = Image.new('RGBA', (S, S), (255, 230, 120, 0)); hot_y.putalpha(hot.split()[3])
planet = Image.alpha_composite(planet, hot_y)

# Atmosphere halo.
halo = Image.new('RGBA', (S, S), (0, 0, 0, 0))
ImageDraw.Draw(halo).ellipse([cx - R - 14, cy - R - 14, cx + R + 14, cy + R + 14], outline=(90, 200, 255, 200), width=22)
halo = halo.filter(ImageFilter.GaussianBlur(20))
img = Image.alpha_composite(img, halo)
img = Image.alpha_composite(img, planet)

# Visor reticle: four cyan corner arcs plus tick marks, with glow.
ret = Image.new('RGBA', (S, S), (0, 0, 0, 0))
rd = ImageDraw.Draw(ret)
RR = R + 170
for a0 in (20, 110, 200, 290):
    rd.arc([cx - RR, cy - RR, cx + RR, cy + RR], a0, a0 + 50, fill=(70, 220, 255, 255), width=34)
for a in (0, 90, 180, 270):
    t = math.radians(a)
    x1, y1 = cx + (RR - 70) * math.cos(t), cy + (RR - 70) * math.sin(t)
    x2, y2 = cx + (RR + 60) * math.cos(t), cy + (RR + 60) * math.sin(t)
    rd.line([(x1, y1), (x2, y2)], fill=(70, 220, 255, 255), width=26)
rglow = ret.filter(ImageFilter.GaussianBlur(24))
img = Image.alpha_composite(img, rglow)
img = Image.alpha_composite(img, rglow)
img = Image.alpha_composite(img, ret)

# Keep everything inside the tile.
final = Image.new('RGBA', (S, S), (0, 0, 0, 0)); final.paste(img, (0, 0), mask)
master = final.resize((1024, 1024), Image.LANCZOS)
master.save(out + '/zebes.png')
master.resize((256, 256), Image.LANCZOS).save(out + '/zebes-256.png')
master.save(out + '/zebes.ico', sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
# Preview sheet for review.
prev = Image.new('RGBA', (1024 + 300, 1024), (40, 40, 40, 255)); prev.paste(master, (0, 0), master)
y = 20
for s in (256, 128, 48, 32, 16):
    t = master.resize((s, s), Image.LANCZOS); prev.paste(t, (1040, y), t); y += s + 20
prev.save(sys.argv[2])
