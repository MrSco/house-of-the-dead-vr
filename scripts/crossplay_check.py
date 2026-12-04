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
ANDROID_SERIAL picks the headset when more than one device is attached.

  python scripts/crossplay_check.py --web [--frames 1800] [--skip-build]

The browser build instead of the Quest (docs/web.md): the same checks between this PC and the WebAssembly build's
m2nettest and m2statetest under Node (python scripts/build_web.py configures its folder; Node from PATH).
"""
import argparse
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_quest  # noqa: E402
import build_web  # noqa: E402
import build_windows  # noqa: E402
import quest_tools as port  # noqa: E402

ANDROID_BUILD = os.path.join(ROOT, 'build_houseofthedead', 'android', build_quest.SET)
PC_BUILD = build_windows.BDIR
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


def pc_exe():
    for p in (os.path.join(PC_BUILD, 'Release', 'm2nettest.exe'), os.path.join(PC_BUILD, 'm2nettest.exe'),
              os.path.join(PC_BUILD, 'm2nettest')):
        if os.path.exists(p): return p
    sys.exit('crossplay_check: no m2nettest in %s' % PC_BUILD)


def state_exe():
    for p in (os.path.join(PC_BUILD, 'm2statetest.exe'), os.path.join(PC_BUILD, 'm2statetest')):
        if os.path.exists(p): return p
    sys.exit('crossplay_check: no m2statetest in %s' % PC_BUILD)


def result(text):
    """m2nettest's last line: (checksums matched, desynced)."""
    line = [l for l in text.splitlines() if l.startswith('m2nettest:')]
    if not line: return 0, True
    words = line[-1].replace(',', ' ').split()
    n = int(words[words.index('checksums') - 1]) if 'checksums' in words else 0
    return n, 'DESYNC' in line[-1]


def web_main(a):
    """This PC against the browser build (WebAssembly under Node): bundles and save states both ways."""
    node = shutil.which('node')
    if not node: sys.exit('crossplay_check: no node (the browser build runs its tools under Node)')
    if not os.path.isdir(build_web.BDIR): sys.exit('crossplay_check: run python scripts/build_web.py first')
    if not os.path.isdir(PC_BUILD): sys.exit('crossplay_check: run python scripts/build_windows.py first')
    if not a.skip_build:
        subprocess.check_call(['cmake', '--build', build_web.BDIR, '--target', 'm2nettest', 'm2statetest'], env=build_web.emsdk_env())
        subprocess.check_call(['cmake', '--build', PC_BUILD, '--target', 'm2nettest', 'm2statetest'], env=build_windows.vs_env())
    os.makedirs(OUT, exist_ok=True)
    fw = lambda p: p.replace(os.sep, '/')   # (Node's file access: forward slashes)

    def run(cmd):
        p = subprocess.run(cmd, capture_output=True, text=True)
        return p.stdout + p.stderr
    pc_net, web_net = [pc_exe(), a.pc_images], [node, os.path.join(build_web.BDIR, 'm2nettest.js'), fw(a.pc_images)]
    pc_st, web_st = [state_exe(), a.pc_images], [node, os.path.join(build_web.BDIR, 'm2statetest.js'), fw(a.pc_images)]
    expect = a.frames // 60
    runs = []
    for name, host, guest, f in (('PC x64 host -> Web wasm32 guest', pc_net, web_net, 'pc-web.bundles'),
                                 ('Web wasm32 host -> PC x64 guest', web_net, pc_net, 'web-pc.bundles')):
        b = fw(os.path.join(OUT, f))
        port.log(name)
        run(host + [str(a.frames), '--host', b, '--inputs', fw(INPUTS)])
        runs.append((name, result(run(guest + [str(a.frames), '--guest', b]))))
    states = []
    args = ['--inputs', fw(INPUTS), '--at', str(a.frames), '--run', '600']
    for name, saver, loader, f in (('PC x64 save -> Web wasm32 load', pc_st, web_st, 'pc-web.m2st'),
                                   ('Web wasm32 save -> PC x64 load', web_st, pc_st, 'web-pc.m2st')):
        s = fw(os.path.join(OUT, f))
        port.log(name)
        run(saver + args + ['--save', s])
        out = run(loader + args + ['--load', s, '--expect', s + '.crc'])
        states.append((name, 'all the same' in out, out))
    return runs, states, expect


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--frames', type=int, default=1800, help='frames per run (a checksum every 60)')
    ap.add_argument('--pc-images', default=PC_IMAGES, help='the ROM set\'s images on this PC')
    ap.add_argument('--skip-build', action='store_true', help='use the m2nettest builds there are')
    ap.add_argument('--web', action='store_true', help='the browser build (WebAssembly under Node) instead of the Quest')
    a = ap.parse_args()
    if a.web:
        runs, states, expect = web_main(a)
        report(runs, states, expect)
    adb = port.find_android()['adb'] or shutil.which('adb')
    if not adb: sys.exit('crossplay_check: no adb')
    if not os.path.isdir(ANDROID_BUILD): sys.exit('crossplay_check: run python scripts/build_quest.py --apk-only first')
    if not os.path.isdir(PC_BUILD): sys.exit('crossplay_check: run python scripts/build_windows.py first')
    if not a.skip_build:
        cmake_build(ANDROID_BUILD)
        subprocess.check_call(['cmake', '--build', PC_BUILD, '--target', 'm2nettest', 'm2statetest'], env=build_windows.vs_env())
    exe = pc_exe()
    os.makedirs(OUT, exist_ok=True)
    env = dict(os.environ, MSYS_NO_PATHCONV='1')

    def sh(cmd):
        p = subprocess.run([adb, 'shell', 'cd %s && %s' % (QUEST_DIR, cmd)], env=env, stdin=subprocess.DEVNULL,
                           capture_output=True, text=True)
        return p.stdout + p.stderr

    def pc(*args):
        p = subprocess.run([exe, a.pc_images, str(a.frames)] + list(args), capture_output=True, text=True)
        return p.stdout + p.stderr

    subprocess.check_call([adb, 'shell', 'mkdir -p ' + QUEST_DIR], env=env)
    subprocess.check_call([adb, 'push', os.path.join(ANDROID_BUILD, 'm2nettest'), os.path.join(ANDROID_BUILD, 'm2statetest'),
                           INPUTS, QUEST_DIR + '/'], env=env, stdout=subprocess.DEVNULL)
    subprocess.check_call([adb, 'shell', 'chmod 755 %s/m2nettest %s/m2statetest' % (QUEST_DIR, QUEST_DIR)], env=env)

    expect = a.frames // 60
    runs = []
    # the PC hosts, the Quest replays
    pc_bundles = os.path.join(OUT, 'pc.bundles')
    port.log('PC host, %d frames' % a.frames)
    pc('--host', pc_bundles, '--inputs', INPUTS)
    subprocess.check_call([adb, 'push', pc_bundles, QUEST_DIR + '/'], env=env, stdout=subprocess.DEVNULL)
    port.log('Quest guest')
    runs.append(('PC x64 host -> Quest arm64 guest', result(sh('./m2nettest %s %d --guest pc.bundles' % (QUEST_IMAGES, a.frames)))))
    # the Quest hosts, the PC replays
    port.log('Quest host, %d frames' % a.frames)
    sh('./m2nettest %s %d --host quest.bundles --inputs hotd_2p.txt' % (QUEST_IMAGES, a.frames))
    quest_bundles = os.path.join(OUT, 'quest.bundles')
    subprocess.check_call([adb, 'pull', QUEST_DIR + '/quest.bundles', quest_bundles], env=env, stdout=subprocess.DEVNULL)
    port.log('PC guest')
    runs.append(('Quest arm64 host -> PC x64 guest', result(pc('--guest', quest_bundles))))

    # save states: saved on one, loaded on the other, its checksums compared for 600 frames
    state_args = '--inputs hotd_2p.txt --at %d --run 600' % a.frames
    pc_state = os.path.join(OUT, 'pc.m2st')
    port.log('PC saves at frame %d' % a.frames)
    subprocess.run([state_exe(), a.pc_images] + state_args.replace('hotd_2p.txt', INPUTS).split() + ['--save', pc_state],
                   capture_output=True, text=True)
    subprocess.check_call([adb, 'push', pc_state, pc_state + '.crc', QUEST_DIR + '/'], env=env, stdout=subprocess.DEVNULL)
    port.log('Quest loads it')
    out = sh('./m2statetest %s %s --load pc.m2st --expect pc.m2st.crc' % (QUEST_IMAGES, state_args))
    states = [('PC x64 save -> Quest arm64 load', 'all the same' in out, out)]
    port.log('Quest saves at frame %d' % a.frames)
    sh('./m2statetest %s %s --save quest.m2st' % (QUEST_IMAGES, state_args))
    quest_state = os.path.join(OUT, 'quest.m2st')
    for f in ('quest.m2st', 'quest.m2st.crc'):
        subprocess.check_call([adb, 'pull', QUEST_DIR + '/' + f, os.path.join(OUT, f)], env=env, stdout=subprocess.DEVNULL)
    port.log('PC loads it')
    p = subprocess.run([state_exe(), a.pc_images] + state_args.replace('hotd_2p.txt', INPUTS).split() +
                       ['--load', quest_state, '--expect', quest_state + '.crc'], capture_output=True, text=True)
    states.append(('Quest arm64 save -> PC x64 load', 'all the same' in p.stdout, p.stdout + p.stderr))

    report(runs, states, expect)


def report(runs, states, expect):
    ok = True
    for name, good, text in states:
        ok &= good
        print('%-34s %s' % (name, 'the same for 600 frames' if good else 'FAILED\n' + text))
    for name, (n, desync) in runs:
        good = n == expect and not desync
        ok &= good
        print('%-34s %d of %d checksums matched%s' % (name, n, expect, '' if good else '  FAILED'))
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
