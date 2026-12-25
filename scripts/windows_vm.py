#!/usr/bin/env python3
"""The Windows builds from a Mac: in a Windows virtual machine on it (Parallels Desktop Pro: prlctl).

build_windows.py and crossplay_check.py use this by themselves on a Mac; nothing needs to be run from here. The VM is
the only Windows one there is, or $HOTD_WIN_VM (its name). It is started when it isn't running, and then stopped again
afterwards (a suspended one is suspended again; one already running is left running).

The VM needs, once: Git, CMake, Python 3 (py), and Visual Studio's Build Tools with the C++ tools (setup.ps1 installs
them), and a user logged in at its desktop (Windows signs in by itself when set so). It sees one folder of this
checkout, build_windows/vm, shared as \\\\Mac\\hotdvr-build only while a script runs. The sources, the generated code
and the fetched libraries go through it to C:\\hotdvr-build, which keeps the objects: the next build is a short one.

Several projects can share one VM. Whoever uses it holds an exclusive flock on ~/.windows-vm/<VM's name>.lock (LOCK_DIR)
from before it looks whether the VM runs until after it stopped it, and the others wait: one build at a time, and
nobody's VM is stopped under them. Another project needs its own SHARE_NAME and DIR, and the same lock.
"""
import contextlib
import json
import os
import shutil
import signal
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SHARE = os.path.join(ROOT, 'build_windows', 'vm')
SHARE_NAME = 'hotdvr-build'
UNC = '\\\\Mac\\' + SHARE_NAME
DIR = 'C:\\hotdvr-build'     # the VM's copy of the checkout
LOCK_DIR = os.path.join(os.path.expanduser('~'), '.windows-vm')   # (the same for every project)
GEN = os.path.join('build_houseofthedead', 'recomp', 'hotd', 'gen')


def log(s):
    print('[vm] ' + s, flush=True)


def prlctl(*a, **kw):
    return subprocess.run([shutil.which('prlctl') or '/usr/local/bin/prlctl'] + list(a), **kw)


def find():
    """(name, state) of the Windows VM to use, or exits saying what is missing."""
    want = os.environ.get('HOTD_WIN_VM')
    try:
        r = prlctl('list', '-a', '-i', '-j', capture_output=True, text=True)
        vms = [(v['Name'], v['State']) for v in json.loads(r.stdout or '[]') if v.get('OS', '').startswith('win')]
    except FileNotFoundError:
        sys.exit('windows_vm: the Windows app is built in a Windows VM on a Mac: install Parallels Desktop (Pro, for prlctl)')
    vms = [v for v in vms if v[0] == want] if want else vms
    if not vms: sys.exit('windows_vm: no Windows VM%s in Parallels Desktop' % (' named %r' % want if want else ''))
    if len(vms) > 1: sys.exit('windows_vm: which VM? set HOTD_WIN_VM to one of: ' + ', '.join(v[0] for v in vms))
    return vms[0]


class VM:
    def __init__(self, name): self.name = name

    def cmd(self, lines, capture=False, retry=True):
        """Runs a batch file of these lines as the VM's user; its output (capture), or True when it succeeded."""
        started = os.path.join(SHARE, 'started')
        with open(os.path.join(SHARE, 'run.cmd'), 'w', encoding='utf-8', newline='\r\n') as f:
            f.write('\n'.join(['@echo off', 'echo 1 >%s\\started' % UNC, 'cd /d C:\\', 'set PYTHONUNBUFFERED=1'] + list(lines)) + '\n')
        for wait in (3, 5, 10, 20, 0):
            if os.path.exists(started): os.remove(started)
            r = prlctl('exec', self.name, '--current-user', 'cmd', '/c', UNC + '\\run.cmd', stdin=subprocess.DEVNULL,
                       **(dict(capture_output=True, text=True, errors='replace') if capture else {}))
            # (just after its start the VM can take one command and refuse the next: only one that never began is sent again)
            if os.path.exists(started) or not retry: break
            if wait: log('the VM did not take the command: again in %d s' % wait)
            time.sleep(wait)
        return r.stdout + r.stderr if capture else r.returncode == 0

    def names(self):
        """the VM's user and computer names (scripts/check_paths.py looks for them in what it built)"""
        out = self.cmd(['echo names=%USERNAME%,%COMPUTERNAME%'], capture=True)
        return [n for l in out.splitlines() if l.startswith('names=') for n in l[6:].strip().split(',') if n]


@contextlib.contextmanager
def session():
    """The VM, this project's alone, running and with the folder shared; as it was again afterwards."""
    import fcntl   # (a Mac's: this file is imported on a PC too)
    for s in (signal.SIGTERM, signal.SIGHUP):   # (killed: the VM is still put back, as with Ctrl+C)
        signal.signal(s, lambda n, _: sys.exit(128 + n))
    os.makedirs(SHARE, exist_ok=True)
    os.makedirs(LOCK_DIR, exist_ok=True)
    name = find()[0]
    with open(os.path.join(LOCK_DIR, name + '.lock'), 'a+') as lock:   # (released when this process ends, however it does)
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            lock.seek(0)
            log('%s is in use (%s): waiting for it' % (name, lock.read().strip()))
            fcntl.flock(lock, fcntl.LOCK_EX)
        lock.truncate(0)
        lock.write('%s, process %d, since %s\n' % (SHARE_NAME, os.getpid(), time.strftime('%H:%M')))
        lock.flush()
        with _running(*find()) as vm: yield vm


@contextlib.contextmanager
def _running(name, state):
    vm = VM(name)
    try:
        if state != 'running':
            log('starting %s (it was %s)' % (name, state))
            prlctl('resume' if state in ('suspended', 'paused') else 'start', name, check=True, stdout=subprocess.DEVNULL)
        prlctl('set', name, '--shf-host-del', SHARE_NAME, capture_output=True)   # (one left by another checkout)
        prlctl('set', name, '--shf-host-add', SHARE_NAME, '--path', os.path.realpath(SHARE), '--mode', 'rw', '--enable', check=True,
               stdout=subprocess.DEVNULL)
        end = time.time() + 240
        while 'ready' not in vm.cmd(['echo ready'], capture=True, retry=False):
            if time.time() > end:
                sys.exit('windows_vm: %s is on, but nothing runs in it: is a user logged in at its desktop, with '
                         'Parallels Tools installed?' % name)
            time.sleep(3)
        yield vm
    finally:
        prlctl('set', name, '--shf-host-del', SHARE_NAME, capture_output=True)
        if state != 'running':
            log('%s %s' % ('suspending' if state == 'suspended' else 'stopping', name))
            prlctl('suspend' if state == 'suspended' else 'stop', name, capture_output=True)


def stage():
    """What the build needs, in the shared folder's src/: the checkout's files, the generated code, the libraries"""
    import apple_sync
    import build_info
    src = os.path.join(SHARE, 'src')
    shutil.rmtree(src, ignore_errors=True)
    for f in apple_sync.files():
        os.makedirs(os.path.dirname(os.path.join(src, f)), exist_ok=True)
        shutil.copy2(os.path.join(ROOT, f), os.path.join(src, f))
    for d in (GEN, os.path.join('third_party', 'quest')):
        shutil.copytree(os.path.join(ROOT, d), os.path.join(src, d))
    with open(os.path.join(src, 'build-commit.txt'), 'w') as f: f.write(build_info.commit(ROOT) + '\n')


def build(zipped=False, targets=()):
    """build_windows.py in the VM; HOTDVR.exe, its zip and its symbols come back into build_windows/ here."""
    if not os.path.isdir(os.path.join(ROOT, GEN)):
        sys.exit('build_windows: no generated code: run  python3 scripts/recompile.py --game houseofthedead  first')
    import build_windows
    import quest_tools as port
    port.quest_thirdparty()     # (fetched and checked here: the VM only gets SDL and the like, with git)
    port.voice_jobs([])
    build_windows.openxr_win()
    stage()
    out = os.path.join(SHARE, 'out')
    shutil.rmtree(out, ignore_errors=True)
    with session() as vm:
        log('HOTDVR.exe in %s' % vm.name)
        # robocopy: 8 and up are errors. extern and the objects are the VM's own, build_windows only this build's.
        keep = ' '.join('%s\\%s' % (DIR, d) for d in ('extern', 'build_windows', 'build_houseofthedead\\win'))
        ok = vm.cmd(['robocopy %s\\src %s /MIR /FFT /NFL /NDL /NJH /NJS /NP /XD %s' % (UNC, DIR, keep),
                     'if errorlevel 8 exit /b 1',
                     'cd /d %s || exit /b 1' % DIR,
                     'if exist build_windows rmdir /s /q build_windows',
                     'py -3 scripts\\setup.py --no-build 2>&1 || exit /b 1',
                     'py -3 scripts\\build_windows.py %s 2>&1 || exit /b 1' % ' '.join(['--zip'] * zipped + ['--target ' + t for t in targets]),
                     'robocopy build_windows %s\\out /E /NFL /NDL /NJH /NJS /NP' % UNC,
                     'if errorlevel 8 exit /b 1',
                     'exit /b 0'])
        names = vm.names()
    if not ok or not os.path.exists(os.path.join(out, 'HOTDVR.exe')): sys.exit('build_windows: failed in the VM (above)')
    # (release.py checks the zip for this Mac's names; here for the VM's)
    import check_paths
    if check_paths.check([os.path.join(out, f) for f in os.listdir(out) if f.endswith(('.zip', '.exe', '.dll'))], names):
        sys.exit("build_windows: the VM's paths or names are in the build (above)")
    shutil.copytree(out, os.path.join(ROOT, 'build_windows'), dirs_exist_ok=True)
    log('built %s' % os.path.join(ROOT, 'build_windows', 'HOTDVR.exe'))


if __name__ == '__main__':
    sys.exit(__doc__)
