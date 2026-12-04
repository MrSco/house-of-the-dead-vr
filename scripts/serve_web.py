#!/usr/bin/env python3
"""The browser build on this machine (docs/web.md): http://localhost:8790/play/

  python scripts/serve_web.py [--port 8790] [--local] [--host 0.0.0.0]

Serves build_web/ (python scripts/build_web.py) at /play/ and the site (site/public: its fonts, its home page) at /,
with the headers the module needs (cross-origin isolation: COOP and COEP), prints crash reports (POST /v1/reports),
and runs the UDP bridge online play travels through at /udp (tools/web/udp_bridge.py), so the page plays online
with every other platform from here. --local lets the bridge reach this network's addresses too (a lobby server or
a LAN host on it). A browser counts only localhost (and https) as secure: another device on the network needs https
for the page to run (shared memory), so test phones and tablets against the deployed page.
"""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'web'))
import udp_bridge  # noqa: E402


def site_headers(path):
    """The site's _headers (Cloudflare's format: a path pattern, then its indented "Name: value" lines, "! Name" taking
    one an earlier rule set away), as a function of a request's path: the deployed page's headers, here too."""
    rules, cur = [], None
    for line in open(os.path.join(ROOT, 'site', 'public', '_headers'), encoding='utf-8'):
        if not line.strip() or line.lstrip().startswith('#'): continue
        if not line[0].isspace():
            cur = (line.strip(), [])
            rules.append(cur)
        elif cur:
            cur[1].append(line.strip())

    def match(pattern, p):
        return p == pattern or (pattern.endswith('*') and p.startswith(pattern[:-1]))

    def headers(p):
        hs = {}
        for pattern, lines in rules:
            if not match(pattern, p): continue
            for l in lines:
                if l.startswith('!'): hs.pop(l[1:].strip(), None)
                elif ':' in l:
                    k, v = l.split(':', 1)
                    hs[k.strip()] = (hs[k.strip()] + ', ' + v.strip()) if k.strip() in hs else v.strip()
        return hs
    return headers(path)


def main(argv=None):
    out = os.path.join(ROOT, 'build_web')
    if not os.path.isfile(os.path.join(out, 'hotdvr.wasm')):
        sys.exit('serve_web: no build in %s (python scripts/build_web.py)' % out)
    udp_bridge.main(argv, static=[('/play/', out), ('/', os.path.join(ROOT, 'site', 'public'))], headers=site_headers)


if __name__ == '__main__':
    main()
