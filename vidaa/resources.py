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
tile.resize((140, 140), Image.Resampling.LANCZOS).save(out / "icon.png")

with (out / "resources.h").open("w") as f:
    glyphs = []
    data = bytearray()
    for scale in [1, 1.5]:
        for size in (19, 22, 27, 44, 54):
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
    # Raster artwork from the TV design. Equivalent pixels on both targets
    # without a runtime image decoder or a filesystem dependency.
    for name in ("ps4", "ps5", "icons"):
        with Image.open(root / "vidaa/art" / (name + ".png")) as png:
            rgba = png.convert("RGBA")
            data = rgba.getchannel("A").tobytes() if name == "icons" else rgba.tobytes("raw", "BGRA")
            f.write(f"enum {{ {name}_w = {png.width}, {name}_h = {png.height} }};\n")
            f.write(f"static const unsigned char {name}_pixels[] =\n")
            for i in range(0, len(data), 96):
                f.write('"' + ''.join('\\x%02x' % byte for byte in data[i:i+96]) + '"\n')
            f.write(";\n")
