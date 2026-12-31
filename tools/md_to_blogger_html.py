#!/usr/bin/env python3
"""Convert a repository Markdown article into a Blogger-ready HTML fragment.

Uses pandoc (`gfm` -> `html5`) and rewrites relative image/link URLs to raw/blob
repository URLs so the output can be pasted directly into Blogger's HTML view.
"""

import argparse
import html
import posixpath
import re
import shutil
import subprocess
import sys
from pathlib import Path
from urllib.parse import urlsplit, urlunsplit

SCOPED_STYLE = """<style>
.abstractx-article {
  font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, Helvetica, Arial, sans-serif;
  line-height: 1.6;
  color: #1f2328;
  max-width: 820px;
}
.abstractx-article h1,
.abstractx-article h2,
.abstractx-article h3 {
  line-height: 1.25;
  margin-top: 1.5em;
  margin-bottom: 0.5em;
}
.abstractx-article h2 {
  border-bottom: 1px solid #d0d7de;
  padding-bottom: 0.25em;
}
.abstractx-article p,
.abstractx-article ul,
.abstractx-article ol {
  margin-top: 0;
  margin-bottom: 1em;
}
.abstractx-article img {
  max-width: 100%;
  height: auto;
  display: block;
  margin: 1em auto;
}
.abstractx-article pre {
  background: #f6f8fa;
  border: 1px solid #d0d7de;
  border-radius: 6px;
  padding: 12px 14px;
  overflow-x: auto;
  font-family: ui-monospace, SFMono-Regular, Menlo, Monaco, Consolas, monospace;
  font-size: 0.9em;
  line-height: 1.45;
}
.abstractx-article code {
  background: #f6f8fa;
  padding: 0.15em 0.35em;
  border-radius: 4px;
  font-family: ui-monospace, SFMono-Regular, Menlo, Monaco, Consolas, monospace;
  font-size: 0.9em;
}
.abstractx-article pre code {
  background: transparent;
  padding: 0;
}
.abstractx-article table {
  border-collapse: collapse;
  width: 100%;
  margin: 1em 0;
  font-size: 0.95em;
}
.abstractx-article th,
.abstractx-article td {
  border: 1px solid #d0d7de;
  padding: 6px 10px;
  text-align: left;
  vertical-align: top;
}
.abstractx-article th {
  background: #f6f8fa;
  font-weight: 600;
}
.abstractx-article blockquote {
  border-left: 4px solid #d0d7de;
  margin: 1em 0;
  padding: 0.2em 1em;
  color: #57606a;
}
</style>
"""


def _is_relative_url(url: str) -> bool:
    if not url or url.startswith("#"):
        return False
    parts = urlsplit(url)
    return not parts.scheme and not parts.netloc


def _resolve_repo_rel(raw_url: str, doc_dir_rel: str) -> tuple[str, str]:
    parts = urlsplit(raw_url)
    path = parts.path
    if path.startswith("/"):
        norm = posixpath.normpath(path.lstrip("/"))
    else:
        norm = posixpath.normpath(posixpath.join(doc_dir_rel, path)) if doc_dir_rel else posixpath.normpath(path)
    return norm, parts.fragment


def _join_base(base: str, rel_path: str, fragment: str) -> str:
    url = base.rstrip("/") + "/" + rel_path.lstrip("/")
    if fragment:
        url = urlunsplit((*urlsplit(url)[:4], fragment))
    return url


def rewrite_urls(fragment_html: str, doc_dir_rel: str, raw_base: str | None, blob_base: str | None) -> str:
    def _sub_attr(attr: str, base: str | None, text: str) -> str:
        if not base:
            return text
        pattern = re.compile(rf'({attr}=")([^"]+)(")')

        def repl(match: re.Match[str]) -> str:
            original = html.unescape(match.group(2))
            if not _is_relative_url(original):
                return match.group(0)
            rel, frag = _resolve_repo_rel(original, doc_dir_rel)
            if rel.startswith(".."):
                return match.group(0)
            rewritten = _join_base(base, rel, frag)
            return f'{match.group(1)}{html.escape(rewritten, quote=True)}{match.group(3)}'

        return pattern.sub(repl, text)

    fragment_html = _sub_attr("src", raw_base, fragment_html)
    fragment_html = _sub_attr("href", blob_base, fragment_html)
    return fragment_html


def convert_markdown(
    input_path: Path,
    repo_root: Path,
    raw_base: str | None,
    blob_base: str | None,
) -> str:
    if shutil.which("pandoc") is None:
        raise RuntimeError("pandoc is required but not installed on PATH.")

    res = subprocess.run(
        ["pandoc", "-f", "gfm", "-t", "html5", "--no-highlight", str(input_path)],
        capture_output=True,
        text=True,
        check=True,
    )
    try:
        doc_dir_rel = input_path.resolve().parent.relative_to(repo_root.resolve()).as_posix()
        if doc_dir_rel == ".":
            doc_dir_rel = ""
    except ValueError:
        doc_dir_rel = ""

    body = rewrite_urls(res.stdout, doc_dir_rel, raw_base, blob_base).strip()
    return f'{SCOPED_STYLE}<div class="abstractx-article">\n{body}\n</div>\n'


def main() -> int:
    ap = argparse.ArgumentParser(description="Convert Markdown article to a Blogger-ready HTML fragment.")
    ap.add_argument("input", type=Path, help="Input Markdown file")
    ap.add_argument("-o", "--output", type=Path, required=True, help="Output HTML file")
    ap.add_argument("--repo-root", type=Path, default=Path(__file__).resolve().parents[1], help="Repository root for resolving relative links")
    ap.add_argument("--repo-raw-base", type=str, default=None, help="Base URL for relative img src paths")
    ap.add_argument("--repo-blob-base", type=str, default=None, help="Base URL for relative link href paths")
    args = ap.parse_args()

    try:
        html_out = convert_markdown(args.input, args.repo_root, args.repo_raw_base, args.repo_blob_base)
    except Exception as e:
        print(f"Error: {e}", file=sys.stderr)
        return 1

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(html_out, encoding="utf-8")
    print(f"Wrote {args.output} ({len(html_out)} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
