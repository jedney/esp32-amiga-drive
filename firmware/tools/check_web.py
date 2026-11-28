#!/usr/bin/env python3
"""Fails the build when a control in the web UI has no tooltip, or a script doesn't parse (docs/WEB_UI.md).

    python tools/check_web.py <web dir>

Every button, link, input and gadget has a plain-language tip: tip="..." on custom elements,
data-tip="..." on native ones. This scans web/**/*.js and *.html for the opening tags of
    <button  <a href  <input (not type=hidden)  <select  <textarea
    <ard-button  <ard-cycle  <ard-toggle  <ard-slider  <ard-dropzone
in markup and template strings, and for registerPage({...}) calls, and reports any without a
tip. `data-tip-ok` opts a tag out where something around it carries the tip (a control inside
an <ard-field>, the native button inside <ard-button>). Creating one of these elements with
document.createElement() is refused too, since the check can't see its tip; build it from
markup instead, or mark the line with a `tip-ok` comment.
Where Node.js is installed, every .js file is also parsed with `node --check` (ES modules
included), so a syntax error fails the build instead of a page in the browser. Without Node the
syntax check is skipped, with a note: Node isn't a build requirement.
Run by tools/pack_web.py before packing. Standard library only.
"""
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

TAGS = ("button", "a", "input", "select", "textarea",
        "ard-button", "ard-cycle", "ard-toggle", "ard-slider", "ard-dropzone")
OPEN = re.compile(r"<(%s)(?=[\s>/])" % "|".join(re.escape(t) for t in sorted(TAGS, key=len, reverse=True)))
CREATE = re.compile(r"createElement\(\s*['\"](%s)['\"]\s*\)" % "|".join(re.escape(t) for t in TAGS))
TIP = re.compile(r"(?:^|[\s\"'`])(?:tip|data-tip|data-tip-ok)(?=[\s=>/\"'`]|$)")


def tag_text(src, start):
    """The opening tag starting at src[start] ('<'), up to its '>', skipping quotes and ${...}."""
    i, depth, quote = start + 1, 0, None
    while i < len(src):
        c = src[i]
        if depth:
            if c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
        elif quote:
            if c == quote:
                quote = None
            elif src.startswith("${", i):
                depth = 1
                i += 1
        elif src.startswith("${", i):
            depth = 1
            i += 1
        elif c in "\"'":
            quote = c
        elif c == ">":
            return src[start:i + 1]
        elif c == "`":  # the template string ended: not markup after all
            return None
        i += 1
    return None


def call_text(src, start):
    """The argument text of a call whose '(' is at src[start], balancing brackets."""
    depth = 0
    for i in range(start, len(src)):
        if src[i] in "([{":
            depth += 1
        elif src[i] in ")]}":
            depth -= 1
            if depth == 0:
                return src[start:i + 1]
    return src[start:]


def check_file(path, rel):
    src = open(path, encoding="utf-8").read()
    problems = []
    line_of = lambda pos: src.count("\n", 0, pos) + 1
    for m in OPEN.finditer(src):
        tag = tag_text(src, m.start())
        if tag is None:
            continue
        name = m.group(1)
        if name == "input" and re.search(r"type\s*=\s*[\"']?hidden", tag):
            continue
        if name == "a" and not re.search(r"\shref\s*=", tag):
            continue
        if not TIP.search(tag[len(name) + 1:]):
            problems.append(f"{rel}:{line_of(m.start())}: <{name}> has no tip (add tip=/data-tip=, or data-tip-ok if its container has one)")
    for m in CREATE.finditer(src):
        line = src[src.rfind("\n", 0, m.start()) + 1:src.find("\n", m.end())]
        if "tip-ok" not in line:
            problems.append(f"{rel}:{line_of(m.start())}: createElement('{m.group(1)}'): build it from markup with a tip, or mark the line tip-ok")
    for m in re.finditer(r"registerPage\s*\(", src):
        if src[:m.start()].rstrip().endswith("function"):
            continue
        args = call_text(src, m.end() - 1)
        if not re.search(r"\btip\s*:", args):
            problems.append(f"{rel}:{line_of(m.start())}: registerPage() without a tip")
    return problems


def syntax_errors(files, web):
    """`node --check` of each .js file (in parallel); [] without Node."""
    node = shutil.which("node")
    if not node:
        return None

    def one(path):
        r = subprocess.run([node, "--check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
        if r.returncode == 0:
            return None
        # Node prints "<file>:<line>", the line, a caret and the error; keep the gist.
        lines = [l for l in r.stderr.splitlines() if l.strip() and not l.lstrip().startswith(("at ", "Node.js"))]
        rel = os.path.relpath(path, web).replace(os.sep, "/")
        return f"{rel}: " + " | ".join(lines[:4])

    with ThreadPoolExecutor(max_workers=8) as ex:
        return [e for e in ex.map(one, files) if e]


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    web = sys.argv[1]
    problems, n, scripts = [], 0, []
    for dirpath, dirnames, filenames in os.walk(web):
        dirnames[:] = sorted(d for d in dirnames if not d.startswith("."))
        for f in sorted(filenames):
            if f.endswith((".js", ".html")):
                n += 1
                p = os.path.join(dirpath, f)
                problems += check_file(p, os.path.relpath(p, web).replace(os.sep, "/"))
                if f.endswith(".js"):
                    scripts.append(p)
    syntax = syntax_errors(scripts, web)
    if problems:
        print("check_web: every control needs a plain-language tip (docs/WEB_UI.md):", file=sys.stderr)
        for p in problems:
            print("  " + p, file=sys.stderr)
    if syntax:
        print("check_web: these scripts don't parse (node --check):", file=sys.stderr)
        for p in syntax:
            print("  " + p, file=sys.stderr)
    if problems or syntax:
        sys.exit(1)
    checked = f"{len(scripts)} scripts parse" if syntax is not None else "syntax not checked (no Node.js)"
    print(f"check_web: {n} files, every control has a tip, {checked}")


if __name__ == "__main__":
    main()
