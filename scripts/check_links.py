#!/usr/bin/env python3
"""Check every link in the repository's markdown files.

For each tracked *.md file: every relative link must name a file or folder that exists, and
every #anchor must name a heading (GitHub's slug rules) or an explicit id in the target file.
Links inside code blocks and code spans are ignored. With --external, http(s) links are also
requested (HEAD, then GET) and must answer below 400; CI leaves that off (no network flakiness).

Usage: python3 -I scripts/check_links.py [--external] [FILE...]
Exit 0 when every link resolves, 1 otherwise.
"""
import os
import re
import subprocess
import sys
import urllib.error
import urllib.request

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
MD_LINK = re.compile(r"!?\[(?:[^\[\]]|\[[^\]]*\])*\]\(\s*<?([^)\s>]+)>?(?:\s+\"[^\"]*\")?\s*\)")
HTML_LINK = re.compile(r"""(?:href|src|srcset)\s*=\s*["']([^"']+)["']""")
HTML_ID = re.compile(r"""<a\s+(?:id|name)\s*=\s*["']([^"']+)["']""")
FENCE = re.compile(r"^\s*(```|~~~)")
CODE_SPAN = re.compile(r"`+[^`]*`+")


def strip_code(text):
    """Blank out fenced blocks and code spans, keeping line numbers."""
    out, fenced = [], False
    for line in text.split("\n"):
        if FENCE.match(line):
            fenced = not fenced
            out.append("")
            continue
        out.append("" if fenced else CODE_SPAN.sub("", line))
    return out


def slug(heading):
    """GitHub's heading anchor: lowercase, drop punctuation, spaces to hyphens."""
    text = re.sub(r"!?\[([^\]]*)\]\([^)]*\)", r"\1", heading)  # links keep their text
    text = re.sub(r"<[^>]+>", "", text)                          # inline HTML
    text = text.replace("`", "").replace("*", "")
    text = text.strip().lower()
    text = re.sub(r"[^\w\- ]", "", text)
    return text.replace(" ", "-")


_anchor_cache = {}


def anchors(path):
    if path not in _anchor_cache:
        found, seen, fenced = set(), {}, False
        with open(path, encoding="utf-8") as f:
            for line in f:
                if FENCE.match(line):
                    fenced = not fenced
                    continue
                if fenced:
                    continue
                m = re.match(r"^#{1,6}\s+(.*?)\s*#*\s*$", line)
                if m:
                    base = slug(m.group(1))
                    n = seen.get(base, 0)
                    seen[base] = n + 1
                    found.add(base if n == 0 else f"{base}-{n}")
                found.update(HTML_ID.findall(line))
        _anchor_cache[path] = found
    return _anchor_cache[path]


def check_external(url):
    for method in ("HEAD", "GET"):
        req = urllib.request.Request(url, method=method,
                                     headers={"User-Agent": "check_links.py"})
        try:
            with urllib.request.urlopen(req, timeout=20) as r:
                if r.status < 400:
                    return None
        except urllib.error.HTTPError as e:
            if method == "GET":
                return f"HTTP {e.code}"
        except (urllib.error.URLError, TimeoutError) as e:
            if method == "GET":
                return str(e)
    return "no answer below 400"


def main(argv):
    external = "--external" in argv
    files = [a for a in argv if not a.startswith("--")]
    if not files:
        # Tracked files plus new ones not yet committed (but not ignored ones, like build/).
        files = subprocess.run(["git", "ls-files", "--cached", "--others", "--exclude-standard",
                                "*.md"], cwd=ROOT, capture_output=True, text=True,
                               check=True).stdout.split()
    errors, checked, urls = [], 0, {}
    for rel in files:
        path = os.path.join(ROOT, rel)
        with open(path, encoding="utf-8") as f:
            lines = strip_code(f.read())
        for n, line in enumerate(lines, 1):
            targets = MD_LINK.findall(line) + [
                t.split()[0] for t in HTML_LINK.findall(line)]
            for target in targets:
                checked += 1
                where = f"{rel}:{n}: {target}"
                if re.match(r"^[a-z]+:", target):
                    if target.startswith(("http://", "https://")):
                        urls.setdefault(target, where)
                    continue
                file_part, _, anchor = target.partition("#")
                dest = path if not file_part else os.path.normpath(
                    os.path.join(os.path.dirname(path), file_part))
                if not os.path.exists(dest):
                    errors.append(f"{where}: no such file")
                    continue
                if anchor and dest.endswith(".md") and anchor not in anchors(dest):
                    errors.append(f"{where}: no heading or id '#{anchor}'")
    if external:
        for url, where in sorted(urls.items()):
            problem = check_external(url)
            if problem:
                errors.append(f"{where}: {problem}")
    for e in errors:
        print(e)
    ext = f", {len(urls)} external {'checked' if external else 'skipped'}"
    print(f"{len(files)} files, {checked} links{ext}: {len(errors)} broken")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
