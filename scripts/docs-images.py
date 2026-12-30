#!/usr/bin/env python3
# The banner of each document, docs/images/<name>.svg: a silver drawing for the page over a stream of light.
# Usage: docs-images.py [name ...]   (default: all). Add a page: draw it in ICONS (a 200 x 200 box) and run this.
import base64, math, os, random, sys, zlib

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "docs", "images")
W, H = 1280, 260

def p(d, **a): return el("path", d=d, **a)
def c(x, y, r, **a): return el("circle", cx=x, cy=y, r=r, **a)
def r(x, y, w, h, rx=10, **a): return el("rect", x=x, y=y, width=w, height=h, rx=rx, **a)
def el(name, **a):
    if a.pop("dot", 0): a.update(fill="url(#s)", stroke="none")       # a filled part
    if a.pop("lit", 0): a.update(stroke="url(#a)")                    # an accent line
    if a.pop("litdot", 0): a.update(fill="url(#a)", stroke="none")    # an accent part
    return "<%s %s/>" % (name, " ".join('%s="%s"' % (k.replace("_", "-"), v) for k, v in a.items()))

def gear(cx, cy, ro, ri, n):
    pts = []
    for i in range(n):
        t = 2 * math.pi * i / n
        for da, rad in ((-.30, ri), (-.18, ro), (.18, ro), (.30, ri)):
            pts.append("%.1f %.1f" % (cx + rad * math.cos(t + da * 2 * math.pi / n * 1.6),
                                      cy + rad * math.sin(t + da * 2 * math.pi / n * 1.6)))
    return p("M" + "L".join(pts) + "Z")

ICONS = {
    # reading and running
    "install": p("M100 22V124M62 88L100 126L138 88", lit=1) + p("M24 122V158Q24 176 42 176H158Q176 176 176 158V122"),
    "usage": r(16, 32, 168, 136, 16) + p("M16 64H184") + c(36, 48, 4, dot=1) + c(52, 48, 4, dot=1) + c(68, 48, 4, dot=1)
             + p("M44 90L70 112L44 134M86 136H124", lit=1),
    "options": p("M20 50H180M20 100H180M20 150H180") + c(66, 50, 17, litdot=1) + c(132, 100, 17, litdot=1) + c(88, 150, 17, litdot=1),
    "features": p("M100 20L182 62L100 104L18 62Z", lit=1) + p("M18 100L100 142L182 100M18 138L100 180L182 138"),
    "anti-cheat": p("M100 18L172 44V96Q172 152 100 184Q28 152 28 96V44Z") + p("M66 100L92 126L138 76", lit=1),
    "reporting": p("M38 30H162Q180 30 180 48V122Q180 140 162 140H98L58 176V140H38Q20 140 20 122V48Q20 30 38 30Z")
                 + p("M100 56V92", lit=1) + c(100, 114, 6, litdot=1),
    "changes": p("M100 14V186") + "".join(c(100, y, 12, fill="#0c0c13") for y in (44, 100, 156))
               + p("M124 44H176M24 100H76M124 156H176", lit=1),
    "performance": p("M28 146A80 80 0 1 1 172 146") + p("M52 150L46 154M46 88L38 84M100 58V48M154 88L162 84M148 150L154 154")
                   + p("M100 124L138 78", lit=1) + c(100, 124, 11, litdot=1),
    # how it is made
    "status": r(52, 52, 96, 96, 12) + r(78, 78, 44, 44, 6, lit=1)
              + p("M76 52V24M100 52V24M124 52V24M76 176V148M100 176V148M124 176V148M52 76H24M52 100H24M52 124H24M176 76H148M176 100H148M176 124H148"),
    "building": p("M100 18L174 58V142L100 182L26 142V58Z") + p("M26 58L100 98L174 58M100 98V182", lit=1),
    "testing": p("M78 20H122M86 20V78L38 158Q30 178 52 178H148Q170 178 162 158L114 78V20")
               + p("M60 126H140", lit=1) + c(88, 150, 6, litdot=1) + c(116, 146, 4, litdot=1),
    "provenance": p("M52 48V152") + c(52, 32, 16) + c(52, 168, 16) + p("M148 72Q148 112 100 116Q56 120 52 140", lit=1) + c(148, 54, 16, lit=1),
    "licenses": p("M48 18H122L156 52V104M96 182H48V18M122 18V52H156") + p("M72 72H112M72 98H126M72 124H100")
                + c(140, 138, 24, lit=1) + p("M126 158L120 186L140 176L160 186L154 158", lit=1),
    "x86_64": r(18, 40, 76, 76, 12) + r(106, 84, 76, 76, 12, lit=1) + p("M36 58L76 98M76 58L36 98")
              + p("M126 122L140 136L164 108", lit=1) + p("M124 50H156V68M146 60L156 70L166 60M76 150H44V132M34 142L44 130L54 142"),
    "msc-bridge": p("M12 128H188M12 150H188") + p("M20 128Q60 24 100 104Q140 24 180 128", lit=1)
                  + p("M46 82V128M72 70V128M100 104V128M128 70V128M154 82V128"),
    "contributing": c(50, 42, 16) + c(50, 158, 16) + c(150, 158, 16, lit=1) + p("M50 58V142")
                    + p("M150 142V74Q150 42 118 42H92M112 22L92 42L112 62", lit=1),
    "security": r(38, 88, 124, 92, 16) + p("M62 88V62Q62 22 100 22Q138 22 138 62V88") + c(100, 126, 10, litdot=1) + p("M100 134V154", lit=1),
    "code-of-conduct": c(74, 74, 24) + c(126, 74, 24, lit=1) + p("M26 168Q28 116 74 116Q96 116 108 130") + p("M92 168Q94 116 126 116Q172 116 174 168", lit=1),
    # stores: a drawing for each, never the store's logo
    "steam": p("M60 84H140Q184 84 184 140Q184 176 162 176Q148 176 134 150H66Q52 176 38 176Q16 176 16 140Q16 84 60 84Z")
             + p("M60 104V132M46 118H74") + c(134, 110, 5, dot=1) + c(148, 124, 5, dot=1)
             + p("M72 66Q56 52 72 38Q88 24 72 10M100 66Q84 52 100 38Q116 24 100 10M128 66Q112 52 128 38Q144 24 128 10", lit=1),
    "epic-games": p("M58 24H142V76Q142 122 100 122Q58 122 58 76Z") + p("M58 40H26Q26 88 64 92M142 40H174Q174 88 136 92", lit=1) + p("M100 122V154M66 178H134Q134 154 100 154Q66 154 66 178"),
    "gog": p("M28 82V160Q28 174 42 174H158Q172 174 172 160V82") + p("M28 82L8 54L88 54L100 82L112 54L192 54L172 82Z") + p("M100 100V148M80 130L100 150L120 130", lit=1),
    "battlenet": p("M34 24L138 144M34 24V52L116 154M34 24H60L152 124") + p("M166 24L62 144M166 24V52L84 154M166 24H140L48 124", lit=1) + p("M130 162L160 128M154 156L176 178M70 162L40 128M46 156L24 178"),
    "ubisoft-connect": c(100, 100, 82) + p("M132 68L112 112L68 132L88 88Z", lit=1) + p("M100 18V34M100 166V182M18 100H34M166 100H182"),
    "ea-app": c(100, 100, 80) + p("M100 68L132 91L120 128H80L68 91Z", lit=1) + p("M100 68V20M132 91L176 76M120 128L146 164M80 128L54 164M68 91L24 76"),
    "rockstar": p("M10 176H190M26 176V92H62V176M62 176V46H106V176M106 176V74H142V176M142 176V110H174V176")
                + p("M76 68H92M76 92H92M76 116H92M76 140H92M40 114H50M40 138H50M118 98H130M118 122H130M154 132H164", lit=1),
    "game-jolt": "".join(r(20 + 20 * x, 34 + 20 * y, 17, 17, 3, **({"litdot": 1} if ch == "o" else {"dot": 1}))
                         for y, row in enumerate(["..#...#..", "...#.#...", "..#####..", ".##o#o##.", "#########", "#.#####.#", "#.#...#.#"])
                         for x, ch in enumerate(row[:8] + row[8:]) if ch != "."),
    # the Linux engine
    "linux-engine": gear(82, 92, 72, 54, 10) + c(82, 92, 22, lit=1) + gear(152, 152, 38, 27, 8) + c(152, 152, 9, litdot=1),
    "steambridge": r(12, 62, 60, 76, 12) + r(128, 62, 60, 76, 12) + p("M84 86H116M106 76L116 86L106 96M116 116H84M94 106L84 116L94 126", lit=1) + p("M28 84H56M28 104H46M144 84H172M144 104H162"),
    "steambridge-protocol": p("M34 18V182M166 18V182") + p("M34 46H156M144 34L156 46L144 58M166 98H44M56 86L44 98L56 110M34 150H156M144 138L156 150L144 162", lit=1),
}

def stream(name):
    # sheets of fine lines that run through the drawing, their own for each page
    rnd = random.Random(zlib.crc32(name.encode()))
    a, b, t = rnd.uniform(30, 58), rnd.uniform(16, 34), rnd.uniform(0, 6.28)
    f, g = rnd.uniform(1.0, 1.7), rnd.uniform(2.1, 3.1)
    lines = []
    for i in range(22):
        k = i / 21
        pts = []
        for j in range(33):
            x = -20 + j * (W + 40) / 32
            u = x / W * 2 * math.pi
            pinch = .22 + .78 * abs(math.sin(u * .5 + t * .3)) ** .8
            y = H / 2 + a * math.sin(u * f + t) * .9 + (k - .5) * 150 * pinch + b * math.sin(u * g + t * 2 + k * 2.2)
            pts.append((x, y))
        d = "M%.0f %.1f" % pts[0]                                      # Catmull-Rom to Bezier
        for j in range(32):
            p0, p1, p2, p3 = pts[max(j - 1, 0)], pts[j], pts[j + 1], pts[min(j + 2, 32)]
            d += "C%.0f %.1f %.0f %.1f %.0f %.1f" % (p1[0] + (p2[0] - p0[0]) / 6, p1[1] + (p2[1] - p0[1]) / 6,
                                                   p2[0] - (p3[0] - p1[0]) / 6, p2[1] - (p3[1] - p1[1]) / 6, *p2)
        lines.append('<path d="%s" opacity="%.2f"/>' % (d, .16 + .6 * math.sin(math.pi * k) ** 2))
    return "".join(lines)

def svg(name, icon):
    box = '<g transform="translate(%d %d) scale(.86)" fill="none" stroke-width="8" stroke-linecap="round" stroke-linejoin="round"' % (W / 2 - 86, H / 2 - 86)
    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" width="{W}" height="{H}">
<defs>
<linearGradient id="g" gradientUnits="userSpaceOnUse" x1="0" x2="{W}"><stop offset="0" stop-color="#18b6ff"/><stop offset=".42" stop-color="#6d5cff"/><stop offset=".68" stop-color="#c2269b"/><stop offset="1" stop-color="#a30f33"/></linearGradient>
<linearGradient id="s" gradientUnits="userSpaceOnUse" x1="20" y1="0" x2="150" y2="200"><stop offset="0" stop-color="#fff"/><stop offset=".35" stop-color="#aeb6c4"/><stop offset=".55" stop-color="#f3f5f9"/><stop offset="1" stop-color="#8b94a5"/></linearGradient>
<linearGradient id="a" gradientUnits="userSpaceOnUse" x1="10" y1="0" x2="190" y2="200"><stop offset="0" stop-color="#4fd0ff"/><stop offset=".5" stop-color="#9b7bff"/><stop offset="1" stop-color="#ff4f7b"/></linearGradient>
<radialGradient id="v" gradientUnits="userSpaceOnUse" cx="{W // 2}" cy="{H // 2}" r="230"><stop offset="0" stop-color="#08080d" stop-opacity=".97"/><stop offset=".5" stop-color="#08080d" stop-opacity=".86"/><stop offset="1" stop-color="#08080d" stop-opacity="0"/></radialGradient>
<linearGradient id="b" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#11121b"/><stop offset="1" stop-color="#07070b"/></linearGradient>
<filter id="f" x="-40%" y="-40%" width="180%" height="180%"><feGaussianBlur stdDeviation="13"/></filter>
<clipPath id="c"><rect width="{W}" height="{H}" rx="22"/></clipPath>
</defs>
<g clip-path="url(#c)">
<rect width="{W}" height="{H}" fill="url(#b)"/>
<g fill="none" stroke="url(#g)" stroke-width="1.4">{stream(name)}</g>
<rect width="{W}" height="{H}" fill="url(#v)"/>
{box} stroke="url(#a)" opacity=".55" filter="url(#f)">{icon.replace('url(#s)', 'url(#a)')}</g>
{box} stroke="url(#s)">{icon}</g>
</g>
<rect x=".75" y=".75" width="{W - 1.5}" height="{H - 1.5}" rx="21.5" fill="none" stroke="#fff" stroke-opacity=".12" stroke-width="1.5"/>
</svg>
'''

def lanes():
    # how each graphics API reaches Metal (docs/FEATURES.md)
    rows = [("Direct3D 9 to 12", "Mullion", "Direct3D 9 in the arm64 app", ""), ("Direct3D 10 to 12", "D3DMetal", "Apple's, 64-bit programs", ""),
            ("Direct3D 12", "VKD3D-Proton", "", "vk"), ("Direct3D 3 to 11", "DXVK", "with d7vk", "vk"), ("Vulkan", "", "", "vk"),
            ("OpenGL 1.0 to 4.6", "WineMetalGL", "", ""), ("OpenCL 3.1", "MetalCL", "", "")]
    top, step, h = 64, 62, 46
    end = top + step * len(rows) - (step - h)
    font = 'font-family="-apple-system,BlinkMacSystemFont,Segoe UI,Helvetica,Arial,sans-serif"'
    o = ['<rect width="1280" height="%d" rx="22" fill="#0c0c13"/>' % (end + 30),
         '<g %s font-size="15" fill="#8b94a5" text-anchor="middle"><text x="170" y="40">What the program uses</text><text x="545" y="40">What runs it</text><text x="1165" y="40">Your Mac</text></g>' % font]
    line = '<path d="M%d %dH%d" stroke="url(#g)" stroke-width="2.5" fill="none"/>'
    text = '<text x="%d" y="%d" font-size="%d" font-weight="%d" fill="%s" text-anchor="middle">%s</text>'
    cell = '<rect x="%d" y="%d" width="%d" height="%d" rx="11" fill="%s" stroke="%s" stroke-opacity=".55" stroke-width="1.5"/>'
    body = []
    for i, (api, lane, note, via) in enumerate(rows):
        y = top + i * step; m = y + h // 2
        o.append(line % (300, m, 800 if via else 1080))
        body += [cell % (40, y, 260, h, "#141520", "#8b94a5"), text % (170, m + 6, 18, 500, "#e9ecf2", api)]
        if lane:
            body += [cell % (390, y, 310, h, "#1a1730", "#9b7bff"), text % (545, m + (6 if not note else -1), 18, 650, "#fff", lane)]
            if note: body.append(text % (545, m + 15, 12, 400, "#aeb6c4", note))
    y0, y1 = top + 2 * step, top + 4 * step + h
    o.append(line % (980, (y0 + y1) // 2, 1080))
    body += [cell % (800, y0, 180, y1 - y0, "#1a1730", "#9b7bff"), text % (890, (y0 + y1) // 2 + 6, 18, 650, "#fff", "MoltenVK"),
             cell % (1080, top, 170, end - top, "#230f1c", "#ff4f7b"), text % (1165, (top + end) // 2 + 9, 28, 700, "#fff", "Metal")]
    return ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1280 %d" width="1280" height="%d"><defs><linearGradient id="g" gradientUnits="userSpaceOnUse" x1="300" x2="1080">'
            '<stop offset="0" stop-color="#18b6ff"/><stop offset=".5" stop-color="#6d5cff"/><stop offset="1" stop-color="#ff4f7b"/></linearGradient></defs>%s<g %s>%s</g></svg>\n'
            % (end + 30, end + 30, "\n".join(o), font, "\n".join(body)))

def hero():
    # the README's: the app icon, from resources/MetalSharp-Wine.png
    with open(os.path.join(OUT, "..", "..", "resources", "MetalSharp-Wine.png"), "rb") as f: png = base64.b64encode(f.read()).decode()
    image = '<image x="%d" y="%d" width="216" height="216" href="data:image/png;base64,%s"/>' % (W / 2 - 108, H / 2 - 108, png)
    s = svg("metalsharp-wine", "")
    return s.replace('</g>\n<rect x=".75"', image + '</g>\n<rect x=".75"')

PAGES = dict({name: (lambda n=name: svg(n, ICONS[n])) for name in ICONS}, **{"lanes": lanes, "metalsharp-wine": hero})
names = sys.argv[1:] or list(PAGES)
os.makedirs(OUT, exist_ok=True)
for name in names:
    with open(os.path.join(OUT, name + ".svg"), "w") as f: f.write(PAGES[name]())
print("%d images in %s" % (len(names), os.path.normpath(OUT)))
