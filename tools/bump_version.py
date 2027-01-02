#!/usr/bin/env python3
"""Change the release version everywhere it is written, in one go.

    python3 tools/bump_version.py 0.2.14

Reads the current version from Cargo.toml and rewrites every release label
(Cargo, qmake, main.cpp, the Windows packaging script, the NSIS installer,
the release-policy test, the build READMEs and site/index.html, and empties
site/downloads.js's offline fallback until tools/update_site_fallback.py
writes the published release). site/docs.html
is intentionally left for manual review so historical feature demos keep their
original version tags. The version being replaced is added to the installer's
upgrade allowlist, so 0.2.13 users can upgrade to 0.2.14 in place.

The files are rewritten byte for byte apart from the version: line endings
and any stray non-UTF-8 bytes are kept. installer/tests/test_release_policy.py
then checks that every label, the website included, agrees.
"""
from pathlib import Path
import re
import sys

R = Path(__file__).resolve().parents[1]


def read(rel):
    return (R / rel).read_bytes().decode('utf-8', 'surrogateescape')


def write(rel, text):
    (R / rel).write_bytes(text.encode('utf-8', 'surrogateescape'))


def exact(old):
    # 0.2.1 must not match inside 0.2.13 or 0.2.1.4.
    return re.compile(r'(?<![\d.])' + re.escape(old) + r'(?!\d|\.\d)')


def sub_once(text, pattern, repl, rel):
    new, n = re.subn(pattern, repl, text, count=1, flags=re.M)
    if n != 1:
        sys.exit(f'{rel}: could not find {pattern!r}')
    return new


def main():
    if len(sys.argv) != 2 or not re.fullmatch(r'\d+\.\d+\.\d+', sys.argv[1]):
        sys.exit(__doc__)
    new = sys.argv[1]
    cargo = read('Cargo.toml')
    old = re.search(r'^version\s*=\s*"([^"]+)"', cargo, re.M).group(1)
    if old == new:
        sys.exit(f'Already at {new}.')
    every = exact(old)

    # Cargo: the workspace version and the three vellora-* packages in the lock.
    write('Cargo.toml', sub_once(cargo, r'^(version\s*=\s*")' + re.escape(old) + '"', r'\g<1>' + new + '"', 'Cargo.toml'))
    lock = read('Cargo.lock')
    lock, n = re.subn(r'(name = "vellora-[a-z]+"\r?\nversion = ")' + re.escape(old) + '"', r'\g<1>' + new + '"', lock)
    if n != 3:
        sys.exit(f'Cargo.lock: expected 3 vellora packages at {old}, found {n}')
    write('Cargo.lock', lock)

    for rel, pat in [
        ('qt-app/vellora.pro', r'^(VERSION = )' + re.escape(old) + r'(?=\r?$)'),
        ('qt-app/src/main.cpp', r'(setApplicationVersion\(QStringLiteral\(")' + re.escape(old) + '"'),
        ('installer/package-qt.ps1', r"(\$Version = ')" + re.escape(old) + "'"),
    ]:
        text = read(rel)
        write(rel, sub_once(text, pat, lambda m: m.group(1) + new + m.group(0)[len(m.group(1)) + len(old):], rel))

    # The previous release in the allowlist, as the policy test lists it.
    test = read('installer/tests/test_release_policy.py')
    allow = re.search(r"\['0\.1\.0'(?:,'[0-9.]+')*\]", test)
    if not allow:
        sys.exit('test_release_policy.py: upgrade allowlist not found')
    prev = re.findall(r"'([0-9.]+)'", allow.group(0))[-1]

    # NSIS: version, the guarded branch, one more allowed upgrade, the comment.
    rel = 'installer/vellora-qt-preview.nsi'
    nsi = read(rel)
    nsi = sub_once(nsi, r'(!define APP_VERSION ")' + re.escape(old) + '"', r'\g<1>' + new + '"', rel)
    branch = re.search(r'!if "\$\{APP_VERSION\}" == "' + re.escape(old) + r'"(.*?)!endif', nsi, re.S)
    if not branch:
        sys.exit(f'{rel}: upgrade branch for {old} not found')
    body = branch.group(1)
    last = re.search(r'(\r?\n)(\s*)\$\{OrIf\} \$0 == "' + re.escape(prev) + '"', body)
    if not last:
        sys.exit(f'{rel}: allowlist entry {prev} not found')
    body = body[:last.end()] + last.group(1) + last.group(2) + '${OrIf} $0 == "' + old + '"' + body[last.end():]
    nsi = nsi[:branch.start()] + '!if "${APP_VERSION}" == "' + new + '"' + body + '!endif' + nsi[branch.end():]
    nsi = sub_once(nsi, re.escape('/' + prev + ' -> ' + old), '/' + prev + '/' + old + ' -> ' + new, rel)
    write(rel, nsi)

    test = every.sub(new, test).replace(allow.group(0), allow.group(0)[:-1] + ",'" + old + "']")
    write('installer/tests/test_release_policy.py', test)

    # READMEs: the allowlist sentence gains the old version, then labels move on.
    readme = read('installer/README.md')
    # Move the labels on first, or the old version just added to the
    # allowlist would be rewritten to the new one too.
    readme = every.sub(new, readme)
    readme = sub_once(readme, re.escape('/' + prev + ' '), '/' + prev + '/' + old + ' ', 'installer/README.md')
    write('installer/README.md', readme)
    write('qt-app/README.md', every.sub(new, read('qt-app/README.md')))

    # Website: version labels and the download links of the current release.
    site = read('site/index.html')
    site, n = every.subn(new, site)
    if not n:
        sys.exit(f'site/index.html: no {old} found')
    write('site/index.html', site)

    # The download page's offline fallback describes the old release, whose
    # files the links no longer name; the new one has no checksums until it
    # is published (tools/update_site_fallback.py writes it then).
    js = read('site/downloads.js')
    js, n = re.subn(r'(// BEGIN release fallback[^\n]*\n).*?(  // END release fallback)',
                    lambda m: m.group(1) + '  const fallback=null;\n' + m.group(2), js, count=1, flags=re.S)
    if n != 1:
        sys.exit('site/downloads.js: release fallback markers not found')
    write('site/downloads.js', js)

    print(f'{old} -> {new}.')
    print(f'Review site/docs.html for {new} and update its <meta name="vellora-version"> and "适用版本" label (keep historical demo tags).')
    print(f'Prepend release {new} with its publication date and tag URL in installer/linux/io.github.mirad_tech.Vellora.metainfo.xml.')
    print(f'For an in-app update card, add qt-app/whats-new/{new}.json and register it in qt-app/resources.qrc.')
    print('Then run: python3 installer/tests/test_release_policy.py')
    print(f'Once v{new} is published, run python3 tools/update_site_fallback.py v{new} for the download page\'s offline fallback.')


if __name__ == '__main__':
    main()
