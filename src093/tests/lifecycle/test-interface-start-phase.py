"""Compile-time regression checks for the actual interface-start predicate.
No adapter, EFI writes, or execution of a generated macOS binary is required.
"""
from pathlib import Path
import os
import re
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
h = (root / 'AirportMtkWlan/AirportItlwmV2.hpp').read_text()
s = (root / 'AirportMtkWlan/AirportItlwmV2.cpp').read_text()
match = re.search(r'bool mtkInterfaceStartAllowed\(\) const\s*\{(.*?)\n    \}', h, re.S)
assert match, 'interface guard missing'
body = match.group(1)
unit = ('struct State { bool interfaceStartReady, cleanupStarted, systemSleeping; '
        'constexpr bool allowed() const {' + body + '\n}};\n')
for ready in (False, True):
    for cleanup in (False, True):
        for sleeping in (False, True):
            values = ','.join(str(v).lower() for v in (ready, cleanup, sleeping))
            expected = str(ready and not cleanup and not sleeping).lower()
            unit += f'static_assert(State{{{values}}}.allowed() == {expected}, "guard");\n'

start = s[s.index('bool AirportItlwm::startImpl'):s.index('void AirportItlwm::stop')]
assert start.count('interfaceStartReady = true;') == 2, 'cover WCL and non-WCL'
for m in re.finditer(r'if \(!fNetIf->start\(this\)\) \{', start):
    preceding = start[:m.start()]
    assert preceding.rstrip().endswith('interfaceStartReady = true;')
    failure = start[m.end():start.index('\n    }', m.end())]
    assert failure.index('interfaceStartReady = false;') < failure.index('super::stop(')
    assert 'releaseAll();' in failure and 'return false;' in failure
    assert start.index('startupComplete = true;') > m.end()
init = s[s.index('bool AirportItlwm::init('):s.index('IOService* AirportItlwm::probe')]
assert 'interfaceStartReady = false;' in init
stop = s[s.index('void AirportItlwm::stop('):s.index('void AirportItlwm::free(')]
assert stop.index('interfaceStartReady = false;') < stop.index('super::stop(')
cleanup = s[s.index('void AirportItlwm::releaseAll()'):s.index('eventHandler(')]
assert cleanup.index('interfaceStartReady = false;') < cleanup.index('bsdInterface->terminate()')

with tempfile.TemporaryDirectory(prefix='mtk-interface-phase-') as tmp:
    p = Path(tmp) / 'guard.cpp'
    p.write_text(unit)
    compiler = shlex.split(os.environ.get('CXX', 'clang++'))
    subprocess.run(compiler + ['-std=c++17', '-fsyntax-only', str(p)],
                   check=True, timeout=30)
print('PASS actual predicate: 8 states; WCL/non-WCL start failure; init/stop/cleanup order')
