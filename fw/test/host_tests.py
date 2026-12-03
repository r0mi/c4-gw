#!/usr/bin/env python3
"""Host tests for the bypass logic. Extracts the REAL functions from main/gateway.c into
small C harnesses (ESP-IDF/FreeRTOS calls stubbed with pthreads), builds them with gcc
and runs them:
  t_engage   engage(): switches only after a 150 ms quiet gap; stays in bypass under
             continuous traffic; keeps feeding the external watchdog while listening
  t_race     8000 mode changes against two transmitters: the relay never moves while a
             transceiver is driving (normal locking path)
  t_timeout  a transmitter stalls holding its lock with its driver enabled (unit, panel,
             both): bypass forces the drivers off before the contacts close, within 400 ms
Usage: python3 test/host_tests.py      (needs gcc + pthreads)
"""
import os, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
SRC = open(os.path.join(HERE, '..', 'main', 'gateway.c')).read()
def grab(start, end):
    i = SRC.index(start); return SRC[i:SRC.index(end, i)]
FN = {
    '@ENGAGE@': grab("static bool engage(void)", "static bool all_alive(void)\n{"),
    '@FORCE@':  grab("static void force_drivers_off(void)", "/* Hand DE/RE back"),
    '@BYPASS@': grab("void gateway_bypass(void)", "/* Wait for a quiet gap on the shared bus"),
}
failed = 0
for name in ('t_engage', 't_race', 't_timeout'):
    src = open(os.path.join(HERE, name + '.c.in')).read()
    for k, v in FN.items():
        src = src.replace(k, v)
    c, exe = f'/tmp/{name}.c', f'/tmp/{name}'
    open(c, 'w').write(src)
    subprocess.run(['gcc', '-O1', '-pthread', '-w', '-o', exe, c], check=True)
    print(f'== {name}', flush=True)
    r = subprocess.run([exe])
    failed += r.returncode != 0
print('ALL PASSED' if not failed else f'{failed} TEST(S) FAILED')
sys.exit(1 if failed else 0)
