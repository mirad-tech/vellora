#!/usr/bin/env python3
"""Write the published release into site/downloads.js's offline fallback.

    python3 tools/update_site_fallback.py            # the latest release
    python3 tools/update_site_fallback.py v0.6.8     # a given tag
    python3 tools/update_site_fallback.py --json release.json

Run it once the release named by site/index.html's download links is
published. The download page shows checksums and the release date from the
GitHub API; when that is unavailable it falls back to this copy, which it uses
only while every static link matches it exactly. tools/bump_version.py empties
the fallback (null) when it moves the links to a new version, since that
release's checksums do not exist yet. published_at is kept exactly as GitHub
gives it (ISO 8601, UTC).
"""
from pathlib import Path
import json
import re
import sys
import urllib.request

R = Path(__file__).resolve().parents[1]
JS = 'site/downloads.js'
API = 'https://api.github.com/repos/mirad-tech/vellora/releases/'
BLOCK = re.compile(r'(  // BEGIN release fallback[^\r\n]*\r?\n)(.*?)(  // END release fallback\r?\n)', re.S)
ISO = re.compile(r'\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z')


def read(rel):
    return (R / rel).read_bytes().decode('utf-8')


def block(release, eol='\n'):
    """The fallback's JavaScript for `release` (a GitHub release object), or null."""
    if release is None:
        return f'  const fallback=null;{eol}'
    tag = release['tag_name']
    if not re.fullmatch(r'v\d+\.\d+\.\d+', tag):
        sys.exit(f'unexpected tag {tag!r}')
    published = release['published_at']
    if not ISO.fullmatch(published):
        sys.exit(f'published_at is not ISO 8601 UTC: {published!r}')
    rows = []
    for asset in release['assets']:
        name = asset['name']
        if name.endswith('.zsync'):
            continue
        digest = asset.get('digest') or ''
        if not re.fullmatch(r'sha256:[0-9a-f]{64}', digest):
            sys.exit(f'{name}: no sha256 digest')
        rows.append(f"      ['{name}',{int(asset['size'])},'{digest[7:]}']")
    if not rows:
        sys.exit(f'{tag}: no assets')
    return (f"  // GitHub release {int(release['id'])}.{eol}"
            f"  const fallback={{{eol}"
            f"    tag_name:'{tag}',published_at:'{published}',{eol}"
            f"    assets:[{eol}" + f',{eol}'.join(rows) + f"{eol}    ]{eol}  }};{eol}")


def rewrite(release):
    # The page uses the fallback only for the release its links name.
    linked = set(re.findall(r'releases/download/(v\d+\.\d+\.\d+)/', read('site/index.html')))
    if linked != {release['tag_name']}:
        sys.exit(f"site/index.html links {sorted(linked)}, not {release['tag_name']}")
    text = read(JS)
    found = BLOCK.search(text)
    if not found:
        sys.exit(f'{JS}: release fallback markers not found')
    eol = '\r\n' if '\r\n' in found.group(1) else '\n'
    text = text[:found.start(2)] + block(release, eol) + text[found.end(2):]
    (R / JS).write_bytes(text.encode('utf-8'))


def main():
    args = sys.argv[1:]
    if args[:1] == ['--json'] and len(args) == 2:
        release = json.loads(Path(args[1]).read_text(encoding='utf-8'))
    elif len(args) <= 1:
        url = API + ('tags/' + args[0] if args else 'latest')
        request = urllib.request.Request(url, headers={'Accept': 'application/vnd.github+json'})
        with urllib.request.urlopen(request, timeout=30) as response:
            release = json.load(response)
    else:
        sys.exit(__doc__)
    rewrite(release)
    print(f"{JS}: fallback set to {release['tag_name']}.")


if __name__ == '__main__':
    main()
