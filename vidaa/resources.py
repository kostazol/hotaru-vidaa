"""vidaa/resources.py - build two glyph atlases, the application identity and the VIDAA tile."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
from package import read_app

root = Path(__file__).resolve().parents[1]
out = root / "out/vidaa"
out.mkdir(parents=True, exist_ok=True)
app = read_app(root)
font_dir = Path("/usr/share/fonts/truetype/dejavu")
notice = Path("/usr/share/doc/fonts-dejavu-core/copyright").read_text()
(out / "font-license.txt").write_text(notice.split("Files: debian/")[0])
(out / "version.h").write_text(
    f'#define VIDAA_NAME "{app["name"]}"\n'
    f'#define VIDAA_PACKAGE "{app["package"]}"\n'
    f'#define VIDAA_RELEASE "{app["version"]}"\n'
    f'#define VIDAA_VERSION VIDAA_NAME "/{app["version"]}"\n'
    f'#define VIDAA_REGISTER "{app["register"]}"\n'
    f'#define VIDAA_CA_FILE "/APPS/pkgs/{app["package"]}/ca.pem"\n'
)

# Share the pinned Hotaru OAuth client definitions without building the webOS
# session manager. No user-specific data is used at build time.
session = (root / "src/chiaki/session_real.c").read_text(encoding="utf-8")
start = session.index("#define PSN_CLIENT_ID ")
oauth = session[start:session.index("\n\n", start)]
if [line.split()[1] for line in oauth.splitlines() if line.startswith("#define ")] != [
    "PSN_CLIENT_ID", "PSN_REDIRECT", "PSN_SCOPE", "PSN_AUTH_URL",
    "PSN_TOKEN_URL", "PSN_CLIENT_SECRET", "PSN_SCOPE_PLAIN",
]:
    raise ValueError("Review Hotaru OAuth configuration")
(out / "hotaru_oauth.h").write_text(oauth + "\n", encoding="utf-8")

# A split directional pad and four action buttons. No platform branding.
tile = Image.new("RGB", (560, 560), "#0d1b32")
draw = ImageDraw.Draw(tile)
for box in [(88, 252, 268, 308), (150, 190, 206, 370)]:
    draw.rounded_rectangle(box, 18, "#81f5ce")
for x, y in [(380, 210), (310, 280), (450, 280), (380, 350)]:
    draw.ellipse((x-29, y-29, x+29, y+29), "#f2f6ff")
draw.rounded_rectangle((350, 28, 532, 120), 20, "#e0ad60")
draw.text((441, 74), "BETA", font=ImageFont.truetype(str(font_dir / "DejaVuSans-Bold.ttf"), 42),
          fill="#141c2c", anchor="mm")
tile.resize((140, 140), Image.Resampling.LANCZOS).save(out / "icon.png")

# The controller artwork is rasterized once at build time. Store runs of identical RGB pixels.
def art(scale):
    unit = 3
    im = Image.new("RGB", (500*unit, 380*unit), "#0b172b")
    d = ImageDraw.Draw(im)
    def rect(x, y, w, h, radius, color):
        d.rounded_rectangle((x*unit, y*unit, (x+w)*unit, (y+h)*unit), radius*unit, color)
    def circle(x, y, radius, color):
        d.ellipse(((x-radius)*unit, (y-radius)*unit, (x+radius)*unit, (y+radius)*unit), fill=color)
    for radius, color in [(186,"#102139"), (160,"#142c46"), (129,"#183853")]:
        circle(250,190,radius,color)
    for x, y, r in [(74,103,5), (420,288,5), (116,327,3), (391,61,3)]:
        circle(x,y,r,"#5abda9")
    for x in (94, 324):
        rect(x, 112, 82, 70, 18, "#527697")
    for offset, color in [(10,"#5482a4"),(0,"#ecf6ff")]:
        rect(78,123+offset,344,131,62,color)
        for side in (-1, 1):
            x = 250+side*148
            circle(x,269+offset,43,color)
            d.polygon([((x+side*a)*unit,(y+offset)*unit) for a,y in
                       [(-77,237),(21,173),(42,267),(36,289),(-32,297)]],color)
    rect(103,173,68,22,6,"#182e49")
    rect(126,150,22,68,6,"#182e49")
    for x, y in [(362,159),(362,207),(338,183),(386,183)]:
        circle(x,y,10,"#1d4862")
    for x in (202, 298):
        circle(x,230,33,"#ecf6ff")
        circle(x,230,26,"#15273e")
        circle(x,230,17,"#405f7d")
    rect(211,145,78,35,12,"#1e3c56")
    rect(230,154,40,6,3,"#81f5ce")
    return im.resize((int(500*scale), int(380*scale)), Image.Resampling.LANCZOS)

with (out / "resources.h").open("w") as f:
    glyphs = []
    data = bytearray()
    for scale in [1, 1.5]:
        for size in (19, 23, 28, 44):
            face = "DejaVuSans-Bold.ttf" if size > 19 else "DejaVuSans.ttf"
            font = ImageFont.truetype(str(font_dir / face), round(size*scale), layout_engine=ImageFont.Layout.BASIC)
            for code in [*range(32, 127), *range(1040, 1104), 1025, 1105, 8226]:
                c = chr(code)
                x, y, w, h = font.getbbox(c, anchor="ls")
                mask = font.getmask(c, mode="L")
                glyphs.append((len(data), x, y, *mask.size, round(font.getlength(c))))
                data.extend(bytes(mask))
    f.write("static const Glyph glyphs[] = {\n")
    for g in glyphs:
        f.write("{%d,%d,%d,%d,%d,%d},\n" % g)
    f.write("};\nstatic const unsigned char atlas[] = {\n")
    for i in range(0, len(data), 64):
        f.write(",".join(map(str, data[i:i+64]))+",\n")
    f.write("};\n")
    from itertools import groupby
    for i, scale in enumerate((1, 1.5)):
        f.write("static const Run controller%d[] = {\n" % i)
        for (r, g, b), group in groupby(art(scale).getdata()):
            f.write("{0x%02x%02x%02x,%d},\n" % (r, g, b, sum(1 for _ in group)))
        f.write("};\n")
