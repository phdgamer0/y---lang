#!/usr/bin/env python3
"""Split BOOK.md into one page per section and build the website into docs/book with mdBook.
usage: python3 scripts/build_book.py [--no-build]     (needs `mdbook` on PATH unless --no-build)
BOOK.md stays the source: book/src is generated and is not committed."""
import pathlib, re, shutil, subprocess, sys

root = pathlib.Path(__file__).resolve().parent.parent
src = root / "book" / "src"
shutil.rmtree(src, ignore_errors=True)
src.mkdir(parents=True)

lines = (root / "BOOK.md").read_text().split("\n")
pages, code = [], False  # [level, title, file name, lines]
intro = []
for line in lines:
    if line.startswith("```"):
        code = not code
    m = None if code else re.match(r"^(#{1,2}) (.+)$", line)
    if m and (m.group(1) == "##" or m.group(2).startswith("Chapter ")) and (pages or m.group(1) == "#"):
        level, title = len(m.group(1)), m.group(2)
        if level == 1:
            name = "ch%02d.md" % int(re.match(r"Chapter (\d+)", title).group(1))
        else:
            num = re.match(r"([\d.]+)", title)
            # unnumbered sections (appendices) are named after their title
            name = ("s" + num.group(1).strip(".").replace(".", "_") if num else re.sub(r"[^a-z0-9]+", "-", title.lower()).strip("-")) + ".md"
        pages.append([level, title, name, []])
    if pages:
        pages[-1][3].append(line)
    else:
        intro.append(line)

assert len({p[2] for p in pages}) == len(pages), "two sections with the same number"
# the opening page: title and the two paragraphs before the contents list (the sidebar replaces that list)
head = "\n".join(intro).split("## Contents")[0].rstrip() + "\n"
(src / "index.md").write_text(head)
summary = ["# Summary", "", "[The y-- Book](index.md)", ""]
for level, title, name, body in pages:
    text = "\n".join(body).rstrip()
    if text.endswith("\n---"):  # the rule between chapters in BOOK.md
        text = text[:-4].rstrip()
    (src / name).write_text(text + "\n")
    summary.append(("" if level == 1 else "  ") + "- [%s](%s)" % (title.replace("`", ""), name))
(src / "SUMMARY.md").write_text("\n".join(summary) + "\n")
print(len(pages), "pages written to", src)

if "--no-build" not in sys.argv:
    subprocess.run(["mdbook", "build", str(root / "book")], check=True)
    # GitHub Pages serves docs/ as the site root: no Jekyll, and the root opens the book
    (root / "docs" / ".nojekyll").write_text("")
    (root / "docs" / "index.html").write_text('<!doctype html><meta charset="utf-8"><meta http-equiv="refresh" content="0; url=book/"><a href="book/">The y-- Book</a>\n')
    print("site built in docs/book")
