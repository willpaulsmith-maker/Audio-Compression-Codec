"""Builds VRAC-User-Guide.pdf from USER_GUIDE.md.
Needs: pip install markdown playwright, then: playwright install chromium"""
import pathlib, re
import markdown
from playwright.sync_api import sync_playwright

here = pathlib.Path(__file__).resolve().parent
RAW = "https://github.com/willpaulsmith-maker/Audio-Compression-Codec/raw/main/"
body = markdown.markdown((here / "USER_GUIDE.md").read_text(encoding="utf-8"), extensions=["tables", "sane_lists"])
body = body.replace('href="../', f'href="{RAW}')
body = re.sub(r'<p>(<img[^>]*alt="([^"]*)"[^>]*>)</p>', r'<figure>\1<figcaption>\2</figcaption></figure>', body)
css = """
@page { size: A4; margin: 20mm 20mm 22mm }
body { font: 11pt/1.5 "Open Sans", "Segoe UI", sans-serif; color: #1b1b1b; margin: 0 }
h1 { font-size: 25pt; line-height: 1.2; margin: 0 0 6pt; color: #005fb8 }
h2 { font-size: 15.5pt; margin: 20pt 0 6pt; break-after: avoid } h2 + p:has(+ table) { break-after: avoid }
p, li { orphans: 3; widows: 3 } li { margin: 3pt 0 } ol, ul { padding-left: 18pt }
a { color: #005fb8 }
code { font: 9.5pt "DejaVu Sans Mono", "Cascadia Mono", monospace; background: #f1f3f5; padding: 1pt 3pt; border-radius: 2pt }
table { border-collapse: collapse; width: 100%; margin: 8pt 0; font-size: 10pt; line-height: 1.4 }
thead { display: table-header-group } tr { break-inside: avoid }
th { text-align: left; border-bottom: 1.2pt solid #005fb8; padding: 4pt 8pt 4pt 0 }
td { border-bottom: .5pt solid #d5d9dd; padding: 3.5pt 8pt 3.5pt 0; vertical-align: top }
td code { white-space: nowrap; background: none; padding: 0; font-size: 9pt }
figure { margin: 10pt 0; break-inside: avoid } figure img { display: block; max-width: 100%; border: .5pt solid #c9ced3 }
img[src*=blind] { width: 62% } figcaption { font-size: 9pt; color: #5d5d5d; margin-top: 3pt }
"""
html = here / "_guide.html"
html.write_text(f'<!doctype html><html lang="en-GB"><meta charset="utf-8"><title>VRAC user guide</title><style>{css}</style>{body}</html>', encoding="utf-8")
foot = '<div style="width:100%;font:8pt Open Sans,Segoe UI,sans-serif;color:#666;padding:0 20mm;display:flex;justify-content:space-between"><span>VRAC user guide</span><span>Page <span class="pageNumber"></span> of <span class="totalPages"></span></span></div>'
try:
    with sync_playwright() as p:
        b = p.chromium.launch(); pg = b.new_page(); pg.goto(html.as_uri())
        pg.pdf(path=str(here / "VRAC-User-Guide.pdf"), prefer_css_page_size=True, print_background=True, display_header_footer=True,
               header_template="<span></span>", footer_template=foot, tagged=True, outline=True)
        b.close()
finally:
    html.unlink()
