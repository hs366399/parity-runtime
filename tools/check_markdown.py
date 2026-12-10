"""Check tracked Markdown for local inline links, heading anchors, and fences."""

from pathlib import Path, PurePosixPath
import posixpath
import re
import subprocess
import sys
from urllib.parse import unquote, urlsplit


FENCE = re.compile(r"^ {0,3}(\x60{3,}|~{3,})(.*)$")
HEADING = re.compile(r"^ {0,3}#{1,6}[ \t]+(.+?)\s*$")
LINK = re.compile(
    r"(?<!\\)!?\[[^\]\n]*\]\(\s*(?:<([^>\n]*)>|([^()\s]*))"
    r"""(?:\s+(?:"[^"\n]*"|'[^'\n]*'|\([^()\n]*\)))?\s*\)"""
)
INLINE_CODE = re.compile(r"(?<!\x60)(\x60+)(?!\x60).*?(?<!\x60)\1(?!\x60)")
COMMENT_OR_CODE = re.compile(r"<!--|" + INLINE_CODE.pattern)


def without_comments(line, in_comment):
    visible = []
    while line:
        if in_comment:
            _, closing, line = line.partition("-->")
            in_comment = not closing
        else:
            opening = next(
                (token for token in COMMENT_OR_CODE.finditer(line) if token[0] == "<!--"),
                None,
            )
            if opening is None:
                visible.append(line)
                break
            visible.append(line[: opening.start()])
            line = line[opening.end() :]
            in_comment = True
    return "".join(visible), in_comment


def markdown_lines(text):
    visible = []
    opening_fence = ""
    opening_number = 0
    in_comment = False
    for number, line in enumerate(text.splitlines(), 1):
        fence = FENCE.match(line)
        if opening_fence:
            if fence and fence[1].startswith(opening_fence) and not fence[2].strip():
                opening_fence = ""
            continue
        if fence and not in_comment:
            opening_fence = fence[1]
            opening_number = number
            continue
        line, in_comment = without_comments(line, in_comment)
        visible.append((number, line))
    return visible, opening_number if opening_fence else None


def heading_anchors(lines):
    anchors = set()
    for _, line in lines:
        heading = HEADING.match(line)
        if not heading:
            continue
        slug = re.sub(r"[^\w -]", "", heading[1].rstrip(" #").lower()).replace(" ", "-")
        anchor = slug
        suffix = 1
        while anchor in anchors:
            anchor = f"{slug}-{suffix}"
            suffix += 1
        anchors.add(anchor)
    return anchors


def local_links(line):
    code_spans = [span.span() for span in INLINE_CODE.finditer(line)]
    for link in LINK.finditer(line):
        if any(start <= link.start() < end for start, end in code_spans):
            continue
        destination = link[1] if link[1] is not None else link[2]
        if destination:
            yield destination


def tracked_paths(root):
    output = subprocess.check_output(["git", "ls-files", "-z"], cwd=root)
    return {entry for entry in output.decode("utf-8").split("\0") if entry}


def check_repository(root):
    paths = tracked_paths(root)
    targets = paths | {str(parent) for name in paths for parent in PurePosixPath(name).parents}
    documents = {}
    anchors = {}
    errors = []
    for name in sorted(paths):
        if not name.lower().endswith(".md"):
            continue
        lines, unclosed = markdown_lines((root / name).read_text(encoding="utf-8"))
        documents[name] = lines
        anchors[name] = heading_anchors(lines)
        if unclosed is not None:
            errors.append(f"{name}:{unclosed}: unclosed code fence")

    checked = 0
    for name, lines in documents.items():
        for number, line in lines:
            for destination in local_links(line):
                try:
                    url = urlsplit(destination)
                except ValueError:
                    errors.append(f"{name}:{number}: invalid link {destination!r}")
                    continue
                if url.scheme or url.netloc:
                    continue
                checked += 1
                target = (
                    posixpath.normpath(posixpath.join(posixpath.dirname(name), unquote(url.path)))
                    if url.path
                    else name
                )
                fragment = unquote(url.fragment)
                if target not in targets or not (root / target).exists():
                    errors.append(f"{name}:{number}: untracked or missing link target {destination!r}")
                elif fragment and target in anchors and fragment not in anchors[target]:
                    errors.append(f"{name}:{number}: missing Markdown anchor {destination!r}")
    return len(documents), checked, errors


def main():
    root = Path(__file__).resolve().parents[1]
    try:
        documents, links, errors = check_repository(root)
    except (OSError, UnicodeError, subprocess.CalledProcessError) as error:
        print(f"Markdown check could not run: {error}", file=sys.stderr)
        return 1
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print(f"Checked {links} local links in {documents} tracked Markdown files.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
