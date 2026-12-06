"""Verify shared registry topology, frozen execution and irreversible retirement."""
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile

jar, emitter, spec = (Path(value).resolve(strict=True) for value in sys.argv[1:4])
if hashlib.sha256(jar.read_bytes()).hexdigest() != '936a262061c914694dfd669a543be24573c45d5aa0ff20a8b96b23d01e050e88':
    raise SystemExit('Expected pinned TLC 2.19')
for suffix, args in (('tla', []), ('cfg', ['cfg'])):
    if subprocess.check_output([str(emitter), *args]) != (spec / ('FileRegistryPhase.' + suffix)).read_bytes():
        raise SystemExit('File registry generated relation drift')
with tempfile.TemporaryDirectory(prefix='file-registry-tlc-') as directory:
    for module, config, failure in (
        ('FileRegistryPhase', 'FileRegistryPhase', None),
        ('FileRegistryGuards', 'FileRegistryGuards', None),
        ('FileRegistryGuards', 'FileRegistryUnsafe', 'Invariant FrozenExecution is violated'),
    ):
        result = subprocess.run(['java', '-jar', str(jar), '-workers', '2', '-metadir', str(Path(directory) / config),
            '-config', config + '.cfg', module + '.tla'], cwd=spec, capture_output=True, text=True, timeout=45)
        output = result.stdout + result.stderr
        okay = result.returncode == 12 and failure in output if failure else (
            result.returncode == 0 and 'Model checking completed. No error' in output)
        if not okay:
            raise SystemExit(output)
        print(config, 'expected counterexample' if failure else 'verified')
