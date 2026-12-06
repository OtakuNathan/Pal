"""Verify the reused grant/ticket relations and the complete ABI caller pin."""
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile

jar, spec = (Path(value).resolve(strict=True) for value in sys.argv[1:3])
if hashlib.sha256(jar.read_bytes()).hexdigest() != '936a262061c914694dfd669a543be24573c45d5aa0ff20a8b96b23d01e050e88':
    raise SystemExit('Expected pinned TLC 2.19')
for name, executable in zip(('ExecutionGatePhase', 'ExecutionGateTicket', 'ExecutionMountPhase'), sys.argv[3:], strict=True):
    for suffix, args in (('tla', []), ('cfg', ['cfg'])):
        if subprocess.check_output([str(Path(executable).resolve()), *args]) != (spec / f'{name}.{suffix}').read_bytes():
            raise SystemExit(f'{name}: generated relation drift')
with tempfile.TemporaryDirectory(prefix='file-scope-tlc-') as directory:
    for model, config, failure in (
        *((name, name, None) for name in ('ExecutionGatePhase', 'ExecutionGateTicket', 'ExecutionMountPhase',
                                          'ExecutionGateSafety', 'ExecutionGateTicketSafety', 'FileScopeLifetime')),
        ('FileScopeLifetime', 'FileScopeLifetimeUnsafe', 'Invariant CallerPin is violated'),
        ('FileScopeLifetime', 'FileScopeReceiptUnsafe', 'Invariant ErrorAfterPoison is violated'),
    ):
        result = subprocess.run(['java', '-jar', str(jar), '-workers', '2', '-metadir', str(Path(directory) / config),
            '-config', config + '.cfg', model + '.tla'], cwd=spec, capture_output=True, text=True, timeout=45)
        output = result.stdout + result.stderr
        okay = result.returncode == 12 and failure in output if failure else (
            result.returncode == 0 and 'Model checking completed. No error' in output)
        if not okay:
            raise SystemExit(output)
        print(config, 'expected counterexample' if failure else 'verified')
