#!/usr/bin/env python3
"""Crossplay check: every app must compute the same game, bit for bit, or online play desyncs (docs/platforms.md,
"The one thing that decides crossplay"). m2nettest records a host run's bundles (the cabinet input of each frame,
the game's state checksum every 60th) on one machine and replays them as the guest on another, which compares the
checksums: any difference in the game's RAM shows as a mismatch. Run it before every release and after any compiler,
flag or runtime change.

  python scripts/crossplay_check.py [--frames 1800] [--skip-build]

Both ways between this PC (Windows x64, MSVC as HOTDVR.exe) and the Quest over adb (arm64): the PC hosts and the Quest replays, then the
Quest hosts and the PC replays. Then save states (online play's drop-in) both ways: m2statetest saves the game
at frame --frames on one, the other loads it and must compute the same checksums for 600 frames on. Needs:
  - the Quest build configured: python scripts/build_quest.py --apk-only (its CMake folder builds m2nettest and
    m2statetest too);
  - the Windows app's build configured: python scripts/build_windows.py (its folder builds m2nettest with the same
    compiler and flags as HOTDVR.exe);
  - the ROM set's images: the PC's from the recompile (--pc-images), the headset's where the app keeps them.
On a Mac it checks the Quest against both of the Mac's builds: the Mac app's (python3 scripts/build_apple.py mac) and
the Windows one, run in the Windows VM (scripts/windows_vm.py).
ANDROID_SERIAL picks the headset when more than one device is attached.
"""
import argparse
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_quest  # noqa: E402
import build_windows  # noqa: E402
import quest_tools as port  # noqa: E402

ANDROID_BUILD = os.path.join(ROOT, 'build_houseofthedead', 'android', build_quest.SET)
PC_BUILD = build_windows.BDIR
MAC_BUILD = os.path.join(ROOT, 'build_houseofthedead', 'mac', build_quest.SET)
PC_IMAGES = os.path.join(ROOT, 'build_houseofthedead', 'recomp', build_quest.SET, 'rom_cache')
QUEST_IMAGES = '/sdcard/Android/data/%s/files/arcade/images' % build_quest.PKG
QUEST_DIR = '/data/local/tmp/m2det'
INPUTS = os.path.join(ROOT, 'scripts', 'inputs', 'hotd_2p.txt')
OUT = os.path.join(ROOT, 'build_houseofthedead', 'crossplay')


def cmake_build(bdir, extra=()):
    cmake, ninja_dir = build_quest.cmake_tools()
    env = dict(os.environ)
    if ninja_dir: env['PATH'] = ninja_dir + os.pathsep + env['PATH']
    subprocess.check_call([cmake, '--build', bdir, '--target', 'm2nettest', 'm2statetest'] + list(extra), env=env)


def program_in(bdir, name):
    for p in (os.path.join(bdir, 'Release', name + '.exe'), os.path.join(bdir, name + '.exe'), os.path.join(bdir, name)):
        if os.path.exists(p): return p
    sys.exit('crossplay_check: no %s in %s' % (name, bdir))


def result(text):
    """m2nettest's last line: (checksums matched, desynced)."""
    line = [l for l in text.splitlines() if l.startswith('m2nettest:')]
    if not line: return 0, True
    words = line[-1].replace(',', ' ').split()
    n = int(words[words.index('checksums') - 1]) if 'checksums' in words else 0
    return n, 'DESYNC' in line[-1]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--frames', type=int, default=1800, help='frames per run (a checksum every 60)')
    ap.add_argument('--pc-images', default=PC_IMAGES, help='the ROM set\'s images on this PC')
    ap.add_argument('--skip-build', action='store_true', help='use the m2nettest builds there are')
    a = ap.parse_args()
    adb = port.find_android()['adb'] or shutil.which('adb')
    if not adb: sys.exit('crossplay_check: no adb')
    if not os.path.isdir(ANDROID_BUILD): sys.exit('crossplay_check: run python scripts/build_quest.py --apk-only first')
    if sys.platform == 'darwin':
        if not os.path.isdir(MAC_BUILD): sys.exit('crossplay_check: run python3 scripts/build_apple.py mac first')
    elif not os.path.isdir(PC_BUILD): sys.exit('crossplay_check: run python scripts/build_windows.py first')
    if not a.skip_build:
        cmake_build(ANDROID_BUILD)
        if sys.platform == 'darwin':
            cmake_build(MAC_BUILD)
            import windows_vm
            windows_vm.build(targets=['m2nettest', 'm2statetest'])
        else: subprocess.check_call(['cmake', '--build', PC_BUILD, '--target', 'm2nettest', 'm2statetest'], env=build_windows.vs_env())
    os.makedirs(OUT, exist_ok=True)
    env = dict(os.environ, MSYS_NO_PATHCONV='1')
    subprocess.check_call([adb, 'shell', 'mkdir -p ' + QUEST_DIR], env=env)
    subprocess.check_call([adb, 'push', os.path.join(ANDROID_BUILD, 'm2nettest'), os.path.join(ANDROID_BUILD, 'm2statetest'),
                           INPUTS, QUEST_DIR + '/'], env=env, stdout=subprocess.DEVNULL)
    subprocess.check_call([adb, 'shell', 'chmod 755 %s/m2nettest %s/m2statetest' % (QUEST_DIR, QUEST_DIR)], env=env)

    if sys.platform == 'darwin':   # both of this Mac's: its own app's build, and Windows' in the VM
        import windows_vm
        ok = check(a, adb, env, 'Mac arm64', MAC_BUILD, OUT, a.pc_images)
        out = os.path.join(windows_vm.SHARE, 'crossplay')
        shutil.rmtree(out, ignore_errors=True)
        shutil.copytree(a.pc_images, os.path.join(out, 'images'))
        with windows_vm.session() as vm:
            ok &= check(a, adb, env, 'PC x64', None, out, os.path.join(out, 'images'), vm)
        shutil.rmtree(out)
    else:
        ok = check(a, adb, env, 'PC x64', PC_BUILD, OUT, a.pc_images)
    sys.exit(0 if ok else 1)


def check(a, adb, env, pc_name, bdir, out_dir, images, vm=None):
    """The four checks between the headset and one build here (bdir's programs; with vm: the VM's, its files in the
    shared out_dir); True when all are the same."""
    def sh(cmd):
        p = subprocess.run([adb, 'shell', 'cd %s && %s' % (QUEST_DIR, cmd)], env=env, stdin=subprocess.DEVNULL,
                           capture_output=True, text=True)
        return p.stdout + p.stderr

    def here(program, *args):
        if vm:
            import windows_vm
            args = [x.replace(windows_vm.SHARE, windows_vm.UNC).replace('/', '\\') if x.startswith(windows_vm.SHARE) else x for x in args]
            return vm.cmd([subprocess.list2cmdline([windows_vm.DIR + '\\build_houseofthedead\\win\\hotd\\%s.exe' % program] + args)], capture=True)
        p = subprocess.run([program_in(bdir, program)] + list(args), capture_output=True, text=True)
        return p.stdout + p.stderr

    inputs = shutil.copy2(INPUTS, out_dir)
    pc_inputs = os.path.join(out_dir, os.path.basename(inputs))
    expect = a.frames // 60
    runs = []
    # the PC hosts, the Quest replays
    pc_bundles = os.path.join(out_dir, 'pc.bundles')
    port.log('%s host, %d frames' % (pc_name, a.frames))
    here('m2nettest', images, str(a.frames), '--host', pc_bundles, '--inputs', pc_inputs)
    subprocess.check_call([adb, 'push', pc_bundles, QUEST_DIR + '/'], env=env, stdout=subprocess.DEVNULL)
    port.log('Quest guest')
    runs.append((pc_name + ' host -> Quest arm64 guest', result(sh('./m2nettest %s %d --guest pc.bundles' % (QUEST_IMAGES, a.frames)))))
    # the Quest hosts, the PC replays
    port.log('Quest host, %d frames' % a.frames)
    sh('./m2nettest %s %d --host quest.bundles --inputs hotd_2p.txt' % (QUEST_IMAGES, a.frames))
    quest_bundles = os.path.join(out_dir, 'quest.bundles')
    subprocess.check_call([adb, 'pull', QUEST_DIR + '/quest.bundles', quest_bundles], env=env, stdout=subprocess.DEVNULL)
    port.log('%s guest' % pc_name)
    runs.append(('Quest arm64 host -> %s guest' % pc_name, result(here('m2nettest', images, str(a.frames), '--guest', quest_bundles))))

    # save states: saved on one, loaded on the other, its checksums compared for 600 frames
    state_args = ['--at', str(a.frames), '--run', '600']
    quest_args = '--inputs hotd_2p.txt ' + ' '.join(state_args)
    pc_state = os.path.join(out_dir, 'pc.m2st')
    port.log('%s saves at frame %d' % (pc_name, a.frames))
    here('m2statetest', images, '--inputs', pc_inputs, *state_args, '--save', pc_state)
    subprocess.check_call([adb, 'push', pc_state, pc_state + '.crc', QUEST_DIR + '/'], env=env, stdout=subprocess.DEVNULL)
    port.log('Quest loads it')
    out = sh('./m2statetest %s %s --load pc.m2st --expect pc.m2st.crc' % (QUEST_IMAGES, quest_args))
    states = [(pc_name + ' save -> Quest arm64 load', 'all the same' in out, out)]
    port.log('Quest saves at frame %d' % a.frames)
    sh('./m2statetest %s %s --save quest.m2st' % (QUEST_IMAGES, quest_args))
    quest_state = os.path.join(out_dir, 'quest.m2st')
    for f in ('quest.m2st', 'quest.m2st.crc'):
        subprocess.check_call([adb, 'pull', QUEST_DIR + '/' + f, os.path.join(out_dir, f)], env=env, stdout=subprocess.DEVNULL)
    port.log('%s loads it' % pc_name)
    out = here('m2statetest', images, '--inputs', pc_inputs, *state_args, '--load', quest_state, '--expect', quest_state + '.crc')
    states.append(('Quest arm64 save -> %s load' % pc_name, 'all the same' in out, out))

    ok = True
    for name, good, text in states:
        ok &= good
        print('%-34s %s' % (name, 'the same for 600 frames' if good else 'FAILED\n' + text))
    for name, (n, desync) in runs:
        good = n == expect and not desync
        ok &= good
        print('%-34s %d of %d checksums matched%s' % (name, n, expect, '' if good else '  FAILED'))
    return ok


if __name__ == '__main__':
    main()
