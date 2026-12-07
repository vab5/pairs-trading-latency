#!/usr/bin/env python3
"""Check every relative Markdown link and image in the project's .md files.

Skips archive/backup_before_* (frozen snapshots of older files) and build/.
Usage: python3 scripts/check_links.py   (exit code 1 if any link is broken)
"""
import os, re, sys
from urllib.parse import unquote

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LINK = re.compile(r'!?\[[^\]]*\]\(([^)\s]+)(?:\s+"[^"]*")?\)')
broken, checked = [], 0
for dirpath, dirnames, filenames in os.walk(ROOT):
    rel = os.path.relpath(dirpath, ROOT)
    dirnames[:] = [d for d in dirnames if not (rel == 'archive' and d.startswith('backup_before'))
                   and not (rel == '.' and d in ('build', '.git'))]
    for name in filenames:
        if not name.endswith('.md'):
            continue
        path = os.path.join(dirpath, name)
        for target in LINK.findall(open(path, encoding='utf-8', errors='replace').read()):
            if re.match(r'^[a-z]+:', target) or target.startswith('#'):
                continue
            checked += 1
            dest = os.path.normpath(os.path.join(dirpath, unquote(target.split('#')[0])))
            if not os.path.exists(dest):
                broken.append((os.path.relpath(path, ROOT), target))
print(f'checked {checked} relative links')
for f, t in broken:
    print(f'BROKEN {f}: {t}')
sys.exit(1 if broken else 0)
