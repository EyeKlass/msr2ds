"""Builds coop_net_test.cpp and tries every way two players can meet, all at once. Windows: needs MSYS2's g++ in PATH.
Usage: python tools/dev/coop_net_test.py <build folder> <sha256 object> [only the cases with this in their name]"""
import os, subprocess, sys, time
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))); out = os.path.abspath(sys.argv[1])
exe = os.path.join(out, 'coop_net_test.exe' if os.name == 'nt' else 'coop_net_test'); m = os.path.join(root, 'native', 'runtime', 'msr')
subprocess.run(['g++', '-std=c++20', '-O2', '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-I' + m, os.path.join(root, 'tools', 'dev', 'coop_net_test.cpp'), os.path.join(m, 'coop_net.cpp'),
                os.path.join(m, 'coop_crypto.cpp'), sys.argv[2], '-o', exe] + (['-lws2_32'] if os.name == 'nt' else ['-lpthread']), check=True)
A, B = 'ABCD-EFGH-JKMN', 'ABCD-EFGH-JKMP'
server = lambda port, *more: ['--port', str(port), '--address', '127.0.0.1', *more]
cases = [  # name, server's arguments, host's, joiner's, the environment
    ('directly, by address', None, [A, '47910'], [A, '0', 'address=127.0.0.1:47910'], {}),
    ('through the server, then directly', server(47921), [A, '47920', 'server=127.0.0.1:47921'], [A, '0', 'server=127.0.0.1:47921'], {}),
    ('only through the server', server(47931), [A, '47930', 'server=127.0.0.1:47931'], [A, '0', 'server=127.0.0.1:47931'], {'PWR_COOP_RELAY': '1'}),
    ('a bad network: 10% lost, 60 to 100 ms each way', server(47941, '--loss', '10', '--delay', '60', '--jitter', '40'), [A, '47940', 'server=127.0.0.1:47941'], [A, '0', 'server=127.0.0.1:47941'], {'PWR_COOP_RELAY': '1'}),
    ('another code: no link', None, [A, '47950', 'expect=none'], [B, '0', 'address=127.0.0.1:47950', 'expect=none'], {}),
    ('the partner starts again', None, [A, '47960', 'restart=1'], [A, '0', 'address=127.0.0.1:47960', 'restart=1'], {}),
]
cases = [c for c in cases if len(sys.argv) < 4 or sys.argv[3] in c[0]]
servers, pairs = [], []
try:
    for name, srv, host, join, env in cases:
        if srv:   # (up before the players start: what is measured is the link)
            began = time.time()
            servers.append(subprocess.Popen([sys.executable, os.path.join(root, 'tools', 'coop-server', 'coop_server.py'), *srv], stdout=subprocess.PIPE, text=True))
            if not servers[-1].stdout.readline().startswith('co-op connection server'): sys.exit('the server did not start: ' + name)
            if time.time() - began > 2: print('(the server took %.1f s to start)' % (time.time() - began))
        e = dict(os.environ, **env)
        pairs.append((name, [subprocess.Popen([exe, role, *a], env=e, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) for role, a in (('host', host), ('join', join))]))
    bad = 0
    for name, pair in pairs:
        print(name)
        for p in pair:
            text, log = p.communicate(timeout=90); bad += p.returncode != 0; print('   ' + text.strip())
            if p.returncode: print('      ' + '\n      '.join(log.strip().split('\n')[-6:]))
    print('FAILED' if bad else 'ALL PASS')
finally:
    for s in servers: s.terminate()
