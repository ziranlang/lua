#!/usr/bin/env python3
"""Every function that compiled-functions.txt names still exists.

A web build only warns about a missing one and then interprets it, so a renamed
function would quietly make Lua slower in browsers."""
import json
import os
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(os.environ.get('ZIRAN_ROOT') or Path(__file__).resolve().parents[3])
MODULE = Path(__file__).resolve().parents[1]
LIST = MODULE / 'compiled-functions.txt'
# A library looked up by name keeps all of its functions.
PROGRAM = 'local names = {...}\nprint(_G[names[1] or "string"])\nfor k in pairs(_G) do print(k, _G[k]) end\n'


def main():
    compiler = ROOT / 'build/ziran-compile'
    environment = {**os.environ, 'ZIRAN_ROOT': str(ROOT)}
    with tempfile.TemporaryDirectory(prefix='lua-functions-') as work:
        source, image = Path(work, 'main.lua'), Path(work, 'main.zx')
        source.write_text(PROGRAM)
        subprocess.run([compiler, 'build', source, '-o', image], check=True, env=environment,
                       stdout=subprocess.DEVNULL)
        details = json.loads(subprocess.run([compiler, 'inspect', image, '--details'], check=True,
                                            env=environment, capture_output=True, text=True).stdout)
    linked = {function['name'] for function in details['functionTable']}
    count, missing = 0, []
    for number, line in enumerate(LIST.read_text().splitlines(), 1):
        if not line or line.startswith('#'):
            continue
        count += 1
        file, name = line.split('\t')
        source = MODULE / file
        if name not in linked and not (source.is_file() and re.search(
                rf'\b{re.escape(name)}\b', source.read_text())):
            missing.append(f'{LIST.name}:{number}: {file} has no function {name}')
    if missing:
        raise SystemExit('FAIL ' + '\n     '.join(missing))
    print(f'PASS {count} functions compiled ahead in web builds exist')


if __name__ == '__main__':
    main()
