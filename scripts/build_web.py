#!/usr/bin/env python3
"""The game in a browser (docs/web.md): build_web/, the page and the module (hotdvr.js, hotdvr.wasm) to serve.

  python scripts/build_web.py [--serve] [--bridge URL] [--site] [--zip]

WebAssembly with threads drawing through WebGL 2, built with Emscripten (emsdk: EMSDK, else ~/emsdk, with its
latest installed and activated) and Ninja: the game (the runtime and the generated code, with no fast math, as every
build: the same game bit for bit, so it plays online with all of them), src/flat with the browser's front end
(src/flat/web), src/core, src/net (online play over a UDP bridge: tools/web/udp_bridge.py), voice chat and
src/platform/web. The page is src/flat/web/shell.

Needs the generated code first (python scripts/recompile.py --game houseofthedead). The ROM set is the player's: the
page asks for it and keeps it in the browser.

  --serve        then serve it at http://localhost:8790/play/ with the bridge (scripts/serve_web.py)
  --bridge URL   the UDP bridge the page's online play uses: wss://host/path, "same" (the page's own server's /udp:
                 serve_web.py's; the default), or "" (none: online play off). ?bridge=URL on the page overrides it.
  --site         copy it into site/public/play/ (git-ignored) for the site's deploy (site/README.md)
  --zip          build_web/HOTDVR-<version>-web.zip: the folder to serve anywhere (with COOP and COEP: docs/web.md)
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import quest_tools as port  # noqa: E402
import build_info  # noqa: E402

SET = 'hotd'
BDIR = os.path.join(ROOT, 'build_houseofthedead', 'web', SET)
OUT = os.path.join(ROOT, 'build_web')
SHELL = os.path.join(ROOT, 'src', 'flat', 'web', 'shell')
PAGE = ['index.html', 'app.js', 'style.css', 'audio-worklet.js']


def log(*a):
    print('[web]', *a, flush=True)


def emsdk_env():
    """emsdk's environment (emsdk_env's), as a dict."""
    root = os.environ.get('EMSDK') or os.path.join(os.path.expanduser('~'), 'emsdk')
    if os.name == 'nt':
        bat = os.path.join(root, 'emsdk_env.bat')
        if not os.path.exists(bat): sys.exit('build_web: no emsdk in %s (EMSDK): https://emscripten.org/docs/getting_started' % root)
        out = subprocess.run('"%s" >nul 2>&1 && set' % bat, shell=True, capture_output=True, text=True).stdout
    else:
        sh = os.path.join(root, 'emsdk_env.sh')
        if not os.path.exists(sh): sys.exit('build_web: no emsdk in %s (EMSDK): https://emscripten.org/docs/getting_started' % root)
        out = subprocess.run(['bash', '-c', 'source "%s" >/dev/null 2>&1 && env' % sh], capture_output=True, text=True).stdout
    env = dict(line.split('=', 1) for line in out.splitlines() if '=' in line)
    env = {k.upper() if os.name == 'nt' else k: v for k, v in env.items()}
    if not env.get('EMSDK'): sys.exit('build_web: emsdk_env gave no environment (emsdk activate latest?)')
    return env


def toolchain(env):
    for d in (os.path.join(env['EMSDK'], 'upstream', 'emscripten'),):
        f = os.path.join(d, 'cmake', 'Modules', 'Platform', 'Emscripten.cmake')
        if os.path.exists(f): return f
    sys.exit('build_web: no Emscripten.cmake in emsdk (emsdk install latest && emsdk activate latest)')


def ninja(env):
    if shutil.which('ninja', path=env.get('PATH')): return []
    try:
        import ninja as n   # (pip install ninja)
        return ['-DCMAKE_MAKE_PROGRAM=' + os.path.join(n.BIN_DIR, 'ninja' + ('.exe' if os.name == 'nt' else '')).replace('\\', '/')]
    except ImportError:
        sys.exit('build_web: no Ninja (pip install ninja)')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--serve', action='store_true', help='serve it afterwards (scripts/serve_web.py)')
    ap.add_argument('--bridge', default='same', help='the UDP bridge for online play (default: same, the server\'s /udp)')
    ap.add_argument('--site', action='store_true', help='copy it into site/public/play/ for the site\'s deploy')
    ap.add_argument('--zip', action='store_true', help='make the zip to hand out')
    ap.add_argument('--target', default='hotdvr_web', help=argparse.SUPPRESS)   # (tests: m2nettest, m2statetest)
    a = ap.parse_args()
    os.chdir(ROOT)
    gen = os.path.join(ROOT, 'build_houseofthedead', 'recomp', SET, 'gen')
    if not os.path.isdir(gen): sys.exit('no generated code in %s: run python scripts/recompile.py --game houseofthedead' % gen)
    port.quest_thirdparty()   # the SDL2 headers (host_sdl.c's SDL) and the voice libraries
    port.voice_jobs([])
    env = emsdk_env()
    subprocess.check_call(['cmake', '-S', ROOT, '-B', BDIR, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
                           '-DCMAKE_TOOLCHAIN_FILE=' + toolchain(env).replace('\\', '/'),
                           '-DM2_ROMSET=' + SET, '-DM2_GAME=houseofthedead', '-DM2_SPIN_SKIP=ON',
                           '-DM2_GEN_ROOT=' + gen.replace('\\', '/')] + ninja(env) + build_info.cmake_args(ROOT), env=env)
    subprocess.check_call(['cmake', '--build', BDIR, '--target', a.target], env=env)
    if a.target != 'hotdvr_web': return
    os.makedirs(OUT, exist_ok=True)
    for n in ('hotdvr.js', 'hotdvr.wasm'):
        shutil.copy2(os.path.join(BDIR, n), os.path.join(OUT, n))
    for n in PAGE:
        shutil.copy2(os.path.join(SHELL, n), os.path.join(OUT, n))
    wasm = os.path.join(OUT, 'hotdvr.wasm')
    bid = port.sha256(wasm)[:32]
    info = {'version': build_info.version(ROOT), 'commit': build_info.commit(ROOT), 'build_id': bid}
    with open(os.path.join(OUT, 'build.js'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('// what this build is (scripts/build_web.py): crash reports carry it\nwindow.HOTD_BUILD = %s;\n' % json.dumps(info))
    with open(os.path.join(OUT, 'config.js'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('// the page\'s settings (scripts/build_web.py --bridge): the UDP bridge online play travels through\n'
                'window.HOTD_CONFIG = %s;\n' % json.dumps({'bridge': a.bridge}))
    size = os.path.getsize(wasm)
    log('built %s: hotdvr.wasm %.1f MB, build id %s' % (OUT, size / 1e6, bid))
    if size > 25 * 1024 * 1024: log('warning: hotdvr.wasm is over 25 MiB, the largest file Cloudflare\'s static assets serve')
    if a.site:
        site = os.path.join(ROOT, 'site', 'public', 'play')
        shutil.rmtree(site, ignore_errors=True)
        shutil.copytree(OUT, site, ignore=shutil.ignore_patterns('*.zip'))
        log('site: %s' % site)
    if a.zip:
        z = os.path.join(OUT, 'HOTDVR-%s-web.zip' % info['version'])
        with zipfile.ZipFile(z, 'w', zipfile.ZIP_DEFLATED) as f:
            for n in ['hotdvr.js', 'hotdvr.wasm', 'build.js', 'config.js'] + PAGE:
                f.write(os.path.join(OUT, n), 'HOTDVR-web/' + n)
        log('zip %s' % z)
    if a.serve:
        subprocess.call([sys.executable, os.path.join(ROOT, 'scripts', 'serve_web.py')])


if __name__ == '__main__':
    main()
