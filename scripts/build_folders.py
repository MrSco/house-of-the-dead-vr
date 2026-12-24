#!/usr/bin/env python3
"""The build folders (build_*/) on another drive, for a computer whose own is small.

  python scripts/build_folders.py --to DIR    # from now on, for every checkout on this computer; moves this one's
  python scripts/build_folders.py             # moves this checkout's to the folder set before, and says where all are
  python scripts/build_folders.py --prune     # deletes the ones whose checkout is gone (git worktrees)

DIR is kept in ~/.config/hotdvr/build-dir ($HOTD_BUILD_DIR comes before it; without either, everything stays in the
checkout). Each build_<name> in a checkout is then a link to DIR/<the checkout's folder name>/build_<name>. The build
scripts make the links by themselves (use()), so a new checkout needs nothing. DIR's path can't have spaces: some of the
tools don't take them. Nothing builds while DIR's drive isn't there.
"""
import argparse
import os
import shutil
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CONFIG = os.path.join(os.path.expanduser('~'), '.config', 'hotdvr', 'build-dir')
NAMES = ['build_houseofthedead', 'build_quest', 'build_windows', 'build_ios', 'build_tvos', 'build_visionos',
         'build_symbols', 'build_release']
OWNER = 'checkout.txt'   # (in each checkout's folder there: the checkout's path)


def configured():
    if os.environ.get('HOTD_BUILD_DIR'): return os.environ['HOTD_BUILD_DIR']
    if os.path.exists(CONFIG): return open(CONFIG, encoding='utf-8').read().strip()
    return ''


def use(move=False):
    """This checkout's links, when a folder is set; a build folder already here stays, unless move."""
    base = configured()
    if not base: return
    if not os.path.isdir(base):
        sys.exit('build_folders: %s is not there: plug its drive in (or change %s)' % (base, CONFIG))
    mine = os.path.join(base, os.path.basename(ROOT))
    owner = os.path.join(mine, OWNER)
    if os.path.exists(owner):
        other = open(owner, encoding='utf-8').read().strip()
        if other != ROOT:
            if os.path.isdir(other): sys.exit('build_folders: %s is the build folder of %s' % (mine, other))
            sys.exit('build_folders: %s was the build folder of %s, which is gone: --prune first' % (mine, other))
    os.makedirs(mine, exist_ok=True)
    with open(owner, 'w', encoding='utf-8') as f: f.write(ROOT + '\n')
    for n in NAMES:
        here, there = os.path.join(ROOT, n), os.path.join(mine, n)
        if os.path.islink(here):
            if os.path.realpath(here) != os.path.realpath(there): sys.exit('build_folders: %s links elsewhere' % here)
            os.makedirs(there, exist_ok=True)
            continue
        if os.path.isdir(here):
            if not move: continue
            if os.path.isdir(there) and os.listdir(there): sys.exit('build_folders: both %s and %s have files' % (here, there))
            print('[folders] moving %s' % n, flush=True)
            shutil.copytree(here, there, symlinks=True, dirs_exist_ok=True)   # (all of it, before the old one goes)
            shutil.rmtree(here)
        os.makedirs(there, exist_ok=True)
        os.symlink(there, here, target_is_directory=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--to', metavar='DIR', help='the folder on the other drive')
    ap.add_argument('--prune', action='store_true', help="delete the build folders of checkouts that are gone")
    a = ap.parse_args()
    if a.to:
        to = os.path.abspath(os.path.expanduser(a.to))
        if ' ' in to: sys.exit('build_folders: a path without spaces, please (some build tools do not take them): %s' % to)
        if not os.path.isdir(to): sys.exit('build_folders: no folder %s' % to)
        os.makedirs(os.path.dirname(CONFIG), exist_ok=True)
        with open(CONFIG, 'w', encoding='utf-8') as f: f.write(to + '\n')
    base = configured()
    if not base: sys.exit('build_folders: everything is in the checkout; --to DIR puts it on another drive')
    if not a.prune: use(move=True)
    for d in sorted(os.listdir(base)):
        owner = os.path.join(base, d, OWNER)
        if not os.path.exists(owner): continue
        checkout = open(owner, encoding='utf-8').read().strip()
        gone = not os.path.isdir(checkout)
        print('%s: %s%s' % (os.path.join(base, d), checkout, ' (gone)' if gone else ''))
        if gone and a.prune: shutil.rmtree(os.path.join(base, d))


if __name__ == '__main__':
    main()
