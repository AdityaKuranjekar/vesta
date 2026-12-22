# Link check for tracked Markdown: relative files, images, and #anchors.
# Stdlib only. External URLs are not fetched; only their syntax is skipped.
import re
import subprocess
import sys
from pathlib import Path
from urllib.parse import unquote

ROOT = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path.cwd()
LINK = re.compile(r'!?\[[^\]]*\]\(\s*<?([^)\s>]+)>?(?:\s+"[^"]*")?\s*\)')
REFDEF = re.compile(r'^\s*\[[^\]]+\]:\s*(\S+)', re.M)
HTML_ATTR = re.compile(r'''(?:href|src)\s*=\s*["']([^"']+)["']''')
HEADING = re.compile(r'^#{1,6}\s+(.*?)\s*#*\s*$', re.M)
FENCE = re.compile(r'^\s*(```|~~~).*?^\s*\1\s*$', re.M | re.S)
INLINE_CODE = re.compile(r'`[^`\n]*`')


def slugify(text: str) -> str:
    text = re.sub(r'<[^>]+>', '', text)
    text = re.sub(r'`', '', text).strip().lower()
    text = re.sub(r'[^\w\- ]', '', text)
    return text.replace(' ', '-')


def anchors_of(path: Path, cache: dict) -> set:
    if path not in cache:
        body = FENCE.sub('', path.read_text(encoding='utf-8', errors='replace'))
        seen, out = {}, set()
        for m in HEADING.finditer(body):
            base = slugify(m.group(1))
            n = seen.get(base, 0)
            out.add(base if n == 0 else f'{base}-{n}')
            seen[base] = n + 1
        cache[path] = out
    return cache[path]


def tracked_markdown() -> list:
    out = subprocess.run(['git', 'ls-files', '*.md'], cwd=ROOT, capture_output=True, text=True, check=True).stdout
    return [ROOT / p for p in out.splitlines() if p and (ROOT / p).is_file()]


def main() -> int:
    cache, errors, checked = {}, [], 0
    for md in tracked_markdown():
        text = md.read_text(encoding='utf-8', errors='replace')
        body = INLINE_CODE.sub('', FENCE.sub('', text))
        targets = LINK.findall(body) + REFDEF.findall(body) + HTML_ATTR.findall(body)
        for raw in targets:
            if re.match(r'^(https?|mailto|ftp):', raw) or raw.startswith('<'):
                continue
            target, _, frag = raw.partition('#')
            target = unquote(target)
            if target == '':
                dest = md
            else:
                dest = (md.parent / target).resolve() if not target.startswith('/') else (ROOT / target.lstrip('/')).resolve()
            checked += 1
            rel = md.relative_to(ROOT).as_posix()
            if not dest.exists():
                errors.append(f'{rel}: missing target "{raw}"')
                continue
            if frag and dest.is_file() and dest.suffix.lower() == '.md':
                if unquote(frag) not in anchors_of(dest, cache):
                    errors.append(f'{rel}: no anchor "#{frag}" in {dest.relative_to(ROOT).as_posix()}')
    for e in errors:
        print(f'FAIL {e}')
    print(f'check_md_links: {checked} local links in {len(tracked_markdown())} tracked markdown files, {len(errors)} broken')
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main())
