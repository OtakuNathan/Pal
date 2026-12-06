"""Generated async file relations and bounded physical/poll join guards.

One task, at most two helper continuations and one read-only receipt query.
This does not prove scheduling fairness, the FF queue budget, repeated receipt
queries, store ordering or arbitrary C++ payload checks.
"""
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile

jar, spec, *emitters = (Path(value).resolve(strict=True) for value in sys.argv[1:])
if hashlib.sha256(jar.read_bytes()).hexdigest() != '936a262061c914694dfd669a543be24573c45d5aa0ff20a8b96b23d01e050e88':
    raise SystemExit('Expected pinned TLC 2.19')
names = ('FileExecutionPhase', 'FileNotifyPhase', 'FileResultSlotPhase', 'FileExecutionOwnerPhase')
for name, emitter in zip(names, emitters, strict=True):
    for suffix, args in (('tla', []), ('cfg', ['cfg'])):
        if subprocess.check_output([str(emitter), *args]) != (spec / f'{name}.{suffix}').read_bytes():
            raise SystemExit(f'{name}: generated relation drift')
with tempfile.TemporaryDirectory(prefix='file-execution-tlc-') as directory:
    models = [(name, name, None) for name in names] + [
        ('FileExecutionGuards', 'FileExecutionGuards', None),
        ('FileExecutionGuards', 'FileExecutionEarlyFreeUnsafe', ('PhysicalJoin', 'PollJoin')),
        ('FileExecutionGuards', 'FileExecutionLostEffectUnsafe', ('KnownEffects',)),
    ]
    for model, config, failure in models:
        result = subprocess.run(['java', '-jar', str(jar), '-workers', '2', '-metadir', str(Path(directory) / config),
            '-config', config + '.cfg', model + '.tla'], cwd=spec, capture_output=True, text=True, timeout=45)
        output = result.stdout + result.stderr
        okay = result.returncode == 12 and any(f'Invariant {name} is violated' in output for name in failure) if failure else (
            result.returncode == 0 and 'Model checking completed. No error' in output)
        if not okay:
            raise SystemExit(output)
        print(config, 'expected counterexample' if failure else 'verified')
