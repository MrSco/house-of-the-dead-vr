#!/usr/bin/env python3
"""A release's downloads, every platform from the same commit (as GoldenEye VR's releases), and their table.

  python scripts/release.py [--apple] [--testflight [ios,tvos,visionos]] [--build N|ios=N,tvos=N,...]
                            [--only quest,frame,phone,windows,mac,ios] [--publish] [--no-build] [--dry-run]

It runs on a Mac or on a Windows PC and builds each download where it can be built:
  - on a Mac: everything there. The Android and Apple apps in this checkout, Windows' in a Windows virtual machine on
    the Mac (scripts/windows_vm.py, started and stopped as needed). The Apple downloads are always included.
  - on a Windows PC: the Android and Windows apps there; the Apple ones on a Mac over ssh ($HOTD_MAC, user@host) with
    --apple or --testflight.

From a clean checkout (no uncommitted changes to tracked files: the builds stamp the commit), the version being
src/quest/AndroidManifest.xml's versionName. Builds into build_release/<version>/, with the names the in-app updater
looks for (src/quest/java/.../UpdateVersion.java: the Quest's APK any name, the others by their suffix):

  house-of-the-dead-vr-<v>.apk              Meta Quest (scripts/build_quest.py --release)
  house-of-the-dead-vr-<v>-frame.apk        Steam Frame (--flavor frame)
  house-of-the-dead-vr-<v>-android.apk      Android phones and tablets (--flavor phone)
  house-of-the-dead-vr-<v>-windows-x64.zip  Windows (scripts/build_windows.py --zip)
  house-of-the-dead-vr-<v>-mac.zip          Mac, Apple silicon (build_apple.py mac)
  house-of-the-dead-vr-<v>-ios.ipa          iPhone and iPad, unsigned for SideStore (build_apple.py device)

Then their SHA-256 into docs/releases/v<version>.md's "## Downloads" (the notes, written by hand above it), and every
build's crash symbols to the private repo (scripts/quest_tools.py symbols: the Quest's, Frame's and phone's
libhotdvr.so, Windows' PDB and exe, and with --apple or --testflight the Mac's dSYMs, the iPhone app's and the
TestFlight archives' of iPhone, Apple TV and Vision Pro: scripts/apple_symbols.py on the Mac). --publish: the GitHub release (tag v<version>, the notes as its text; a
pre-release for a version with a suffix, 0.4.1-test.1), created, or its assets replaced when it exists. Publishing a
release also announces it on Discord (.github/workflows/discord-release.yml). --no-build: what build_release/<version>
already holds (build, check the downloads, then publish them). --dry-run: builds and checks the downloads, and
nothing else: no notes, no symbols, nothing sent anywhere (uncommitted changes are fine). Publishing and the symbols
use gh's sign-in for the repository's owner, also when another account is gh's active one.

Every download is checked for the build machines' folders and names first (scripts/check_paths.py: C:\\Users\\<name>,
/Users/<name>, /home/<name>, this machine's user and host names, $HOTD_MAC's): with any, nothing is published.

--testflight: the iPhone and iPad, Apple TV and Vision Pro apps to TestFlight too (or the platforms listed), signed
for the App Store on the Mac: scripts/apple/testflight.sh in this checkout, or in the copy apple_sync.py made from a PC,
with the account's settings the Mac keeps outside the repository (scripts/apple/README.md). Build numbers rise per
platform: each one's is the versionCode, or the one after the highest App Store Connect has for that platform when that is higher
(testflight.sh <platform> next); --build gives them (one number for all, or ios=11,tvos=12,visionos=12).
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO = 'MrSco/house-of-the-dead-vr'
ON_MAC = sys.platform == 'darwin'
MAC = None if ON_MAC else os.environ.get('HOTD_MAC')  # from a PC: user@host of the Mac that builds the Apple apps (ssh)
MAC_DIR = 'src/house-of-the-dead-vr'   # (under the Mac's home folder: apple_sync.py --dest)
NDK = '28.2.13676358'   # the releases' Android compiler (r28c, as 0.8.3's): the same on every machine
TESTFLIGHT = ['ios', 'tvos', 'visionos']
# (key, file suffix, what it is for, how to say it in the table)
PLATFORMS = [
    ('quest', '.apk', 'Meta Quest 3 (and 3S)'),
    ('windows', '-windows-x64.zip', 'Windows PC (flat: mouse, pads, light guns)'),
    ('mac', '-mac.zip', 'Mac, Apple silicon (flat; experimental)'),
    ('phone', '-android.apk', 'Android phones and tablets (experimental)'),
    ('ios', '-ios.ipa', 'iPhone and iPad via SideStore (experimental)'),
    ('frame', '-frame.apk', 'Steam Frame (experimental, untested)'),
]


def log(s):
    print('[release] ' + s, flush=True)


def run(cmd, **kw):
    log(' '.join(cmd[:6]) + (' ...' if len(cmd) > 6 else ''))
    subprocess.check_call(cmd, **kw)


def git(*a):
    return subprocess.run(['git'] + list(a), cwd=ROOT, capture_output=True, text=True, check=True).stdout.strip()


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
    return h.hexdigest()


def on_mac(cmd):
    """the command line for cmd in the Mac's checkout: this one, or over ssh the copy apple_sync.py made"""
    return ['bash', '-c', 'cd "$0" && ' + cmd, ROOT] if ON_MAC else ['ssh', MAC, 'cd ~/%s && %s' % (MAC_DIR, cmd)]


def from_mac(path, dest):
    """a file of the Mac's checkout"""
    if ON_MAC: shutil.copy2(os.path.join(ROOT, path), dest)
    else: run(['scp', '%s:~/%s/%s' % (MAC, MAC_DIR, path), dest])


def build(key, out, name):
    py = sys.executable
    if key in ('quest', 'frame', 'phone'):
        run([py, os.path.join(ROOT, 'scripts', 'build_quest.py'), '--release', '--apk-only', '--flavor', key])
        src = {'quest': ('arcade', 'hotdvr.apk'), 'frame': ('arcade', 'hotdvr-frame.apk'),
               'phone': ('phone', 'hotdvr-android.apk')}[key]
        shutil.copy2(os.path.join(ROOT, 'build_quest', *src), os.path.join(out, name))
    elif key == 'windows':
        run([py, os.path.join(ROOT, 'scripts', 'build_windows.py'), '--zip'])
        z = [f for f in os.listdir(os.path.join(ROOT, 'build_windows')) if f.endswith('-windows.zip')]
        z = max(z, key=lambda f: os.path.getmtime(os.path.join(ROOT, 'build_windows', f)))
        shutil.copy2(os.path.join(ROOT, 'build_windows', z), os.path.join(out, name))
    elif key in ('mac', 'ios'):
        if key == 'mac':
            run(on_mac('python3 scripts/build_apple.py mac && cd build_houseofthedead/mac/hotd && rm -f hotdvr-mac.zip && '
                       'ditto -c -k --keepParent "House of the Dead VR.app" hotdvr-mac.zip'))
            from_mac('build_houseofthedead/mac/hotd/hotdvr-mac.zip', os.path.join(out, name))
        else:
            run(on_mac('python3 scripts/build_apple.py device --app --ipa'))
            from_mac('build_ios/HouseOfTheDeadVR-%s.ipa' % version(), os.path.join(out, name))


def testflight_builds(a):
    """{platform: build number} for --testflight, the explicit --build's or each platform's next"""
    plats = [p for p in a.testflight.split(',') if p]
    bad = [p for p in plats if p not in TESTFLIGHT]
    if bad: sys.exit('release: --testflight takes %s (not %s)' % (','.join(TESTFLIGHT), ','.join(bad)))
    given = {}
    if a.build:
        if '=' not in a.build: given = {p: a.build for p in plats}
        else: given = dict(kv.split('=', 1) for kv in a.build.split(','))
    man = open(os.path.join(ROOT, 'src', 'quest', 'AndroidManifest.xml'), encoding='utf-8').read()
    code = int(re.search(r'android:versionCode="([^"]+)"', man).group(1))
    out = {}
    for p in plats:
        if p in given:
            out[p] = int(given[p])
            continue
        nxt = subprocess.run(on_mac('bash scripts/apple/testflight.sh %s next' % p), capture_output=True, text=True)
        if nxt.returncode or not nxt.stdout.strip().isdigit():
            sys.exit('release: no next %s build number from App Store Connect (%s); give it: --build %s=N'
                     % (p, (nxt.stderr or nxt.stdout).strip()[-300:], p))
        out[p] = max(code, int(nxt.stdout.strip()))
    return out


def version():
    man = open(os.path.join(ROOT, 'src', 'quest', 'AndroidManifest.xml'), encoding='utf-8').read()
    return re.search(r'android:versionName="([^"]+)"', man).group(1)


def table(out, v, commit):
    rows = ['## Downloads', '', '| File | For | SHA-256 |', '| --- | --- | --- |']
    for key, suffix, what in PLATFORMS:
        f = 'house-of-the-dead-vr-%s%s' % (v, suffix)
        if os.path.exists(os.path.join(out, f)):
            rows.append('| `%s` | %s | `%s` |' % (f, what, sha256(os.path.join(out, f))))
    rows += ['', 'Build %s. Every download is built from the same commit. None contains any of the game: bring your '
                 'own MAME ROM set (`hotd.zip` or `hotd.7z`, Revision A).' % commit, '']
    return '\n'.join(rows)


def preflight(keys, a):
    """what would stop the release later on, before anything is built"""
    import quest_tools
    if not os.path.isdir(os.path.join(ROOT, 'build_houseofthedead', 'recomp', 'hotd', 'gen')):
        sys.exit('release: no generated code: run  python scripts/recompile.py --game houseofthedead  first')
    if {'quest', 'frame', 'phone'} & set(keys) and not quest_tools.release_key():
        sys.exit('release: no release key on this machine (%s): the Android apps would not install over the last ones. '
                 'Copy it from where the last release was built' % quest_tools.RELEASE_DIR)
    if {'quest', 'frame', 'phone'} & set(keys):
        ndk = os.path.basename(quest_tools.find_android()['ndk'].rstrip('/\\'))
        if ndk != NDK: sys.exit('release: the releases are built with NDK %s, not %s: sdkmanager "ndk;%s", and '
                                'ANDROID_NDK_HOME when there are several' % (NDK, ndk, NDK))
    if ON_MAC and 'windows' in keys:
        import windows_vm
        windows_vm.find()
    if not a.dry_run:
        r = subprocess.run(['gh', 'repo', 'view', quest_tools.CRASH_REPO, '--json', 'name'], capture_output=True, text=True,
                           env=quest_tools.gh_env(quest_tools.CRASH_REPO))
        if r.returncode: sys.exit('release: gh cannot reach %s: %s' % (quest_tools.CRASH_REPO, r.stderr.strip()[-300:]))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--apple', action='store_true', help='from a PC: the Mac app and the iOS IPA too, on the Mac ($HOTD_MAC)')
    ap.add_argument('--only', help='these platforms only (comma-separated keys)')
    ap.add_argument('--publish', action='store_true', help='create or update the GitHub release')
    ap.add_argument('--no-build', action='store_true', help='the downloads already in build_release/<version>')
    ap.add_argument('--testflight', nargs='?', const=','.join(TESTFLIGHT), metavar='PLATFORMS',
                    help='also upload to TestFlight: %s (default all)' % ','.join(TESTFLIGHT))
    ap.add_argument('--build', help='the TestFlight build number: N for all, or ios=N,tvos=N,visionos=N')
    ap.add_argument('--dry-run', action='store_true', help='build and check the downloads, and send or write nothing else')
    a = ap.parse_args()
    sys.path.insert(0, os.path.join(ROOT, 'scripts'))
    import build_folders
    build_folders.use()
    if a.dry_run and (a.publish or a.testflight): sys.exit('release: --dry-run sends nothing: without --publish and --testflight')
    a.apple = a.apple or ON_MAC
    if (a.apple or a.testflight) and not a.no_build and not ON_MAC and not MAC:
        sys.exit('release: --apple and --testflight build on the Mac: set HOTD_MAC to its user@host')
    if not a.no_build and not a.dry_run and git('status', '--porcelain', '--untracked-files=no'):
        sys.exit('release: uncommitted changes (the builds stamp the commit): commit them first')
    v, commit = version(), git('rev-parse', '--short=8', 'HEAD')
    quest_apk = os.path.join(ROOT, 'build_release', v, 'house-of-the-dead-vr-%s.apk' % v)
    if a.no_build and os.path.exists(quest_apk):   # (the commit the downloads were built from: the Quest APK's stamp)
        import zipfile
        info = zipfile.ZipFile(quest_apk).read('assets/build-info.txt').decode()
        commit = re.search(r'commit=([0-9a-f]+)', info).group(1)[:8]
    keys = [k for k, _, _ in PLATFORMS if (a.apple or k not in ('mac', 'ios'))]
    if a.only: keys = [k for k in keys if k in a.only.split(',')]
    out = os.path.join(ROOT, 'build_release', v)
    os.makedirs(out, exist_ok=True)
    log('v%s at %s: %s' % (v, commit, ', '.join(keys)))
    if not a.no_build:
        preflight(keys, a)
        if ('mac' in keys or 'ios' in keys) and not ON_MAC:
            run([sys.executable, os.path.join(ROOT, 'scripts', 'apple_sync.py'), '--dest', MAC_DIR])
        for key, suffix, _ in PLATFORMS:
            if key in keys: build(key, out, 'house-of-the-dead-vr-%s%s' % (v, suffix))
    # no build machine's folder or name in any download (scripts/check_paths.py): never published with one
    import check_paths
    leaks = check_paths.check([out], log=log)   # (before anything is sent anywhere: TestFlight, the symbols)
    if leaks:
        sys.exit('release: build machine paths or names in %d binaries in build_release/%s (above): not published; '
                 'fix the build (docs/platforms.md, "Releases") and build again' % (len(leaks), v))
    if a.dry_run:
        for f in sorted(os.listdir(out)): log('  %s  %s' % (sha256(os.path.join(out, f))[:16], f))
        return log('dry run: the downloads are in build_release/%s; nothing was sent, no notes written' % v)
    if a.testflight and not a.no_build:
        if not ('mac' in keys or 'ios' in keys) and not ON_MAC:
            run([sys.executable, os.path.join(ROOT, 'scripts', 'apple_sync.py'), '--dest', MAC_DIR])
        builds = testflight_builds(a)
        log('TestFlight: ' + ', '.join('%s build %d' % kv for kv in builds.items()))
        for p, b in builds.items():
            run(on_mac('bash scripts/apple/testflight.sh %s %d --upload' % (p, b)))
            log('TestFlight: v%s %s build %d uploaded (App Store Connect processes it, then it reaches the testers)' % (v, p, b))
    if not a.no_build:   # every build's crash symbols (the TestFlight archives' dSYMs too) to the private repository
        apple = 'mac' in keys or 'ios' in keys or bool(a.testflight)
        run([sys.executable, os.path.join(ROOT, 'scripts', 'quest_tools.py'), 'symbols'] + (['--apple'] if apple else []))
    # the notes' downloads table (written over the old one)
    notes = os.path.join(ROOT, 'docs', 'releases', 'v%s.md' % v)
    os.makedirs(os.path.dirname(notes), exist_ok=True)
    text = open(notes, encoding='utf-8').read() if os.path.exists(notes) else '# House of the Dead VR %s\n\n' % v
    text = re.sub(r'\n## Downloads\n.*', '\n', text, flags=re.S).rstrip('\n') + '\n\n' + table(out, v, commit)
    open(notes, 'w', encoding='utf-8', newline='\n').write(text)
    log('notes: %s' % notes)
    files = [os.path.join(out, f) for f in sorted(os.listdir(out))]
    for f in files: log('  %s  %s' % (sha256(f)[:16], os.path.basename(f)))
    if not a.publish: return
    tag = 'v' + v
    import quest_tools
    env = quest_tools.gh_env(REPO)
    exists = subprocess.run(['gh', 'release', 'view', tag, '-R', REPO], capture_output=True, env=env).returncode == 0
    if exists:
        run(['gh', 'release', 'upload', tag, '-R', REPO, '--clobber'] + files, env=env)
        run(['gh', 'release', 'edit', tag, '-R', REPO, '--notes-file', notes], env=env)
    else:
        run(['gh', 'release', 'create', tag, '-R', REPO, '--title', 'House of the Dead VR ' + v, '--notes-file', notes,
             '--target', git('rev-parse', commit)] + (['--prerelease'] if '-' in v else ['--latest']) + files, env=env)
    log('published %s' % tag)


if __name__ == '__main__':
    main()
