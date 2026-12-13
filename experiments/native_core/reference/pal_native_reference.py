"""Production-Python oracle child identified by ``reference_launch`` in ``python_edge.hpp``.

The launcher supplies the interpreter and literal arguments for this module; no
shell, embedded Portal bridge or native resident. Each process owns exactly one
invocation. Its parent, never this module, supervises and reaps the child.

The resident is the real Python one: ``PalCore``, its turn executor, execution
runtime, memory service, prompt/codec pipeline and checkpoint restore run
unchanged. Only the model, tool and delivery ends are scripted, and each end
consumes exactly the verified fixture record matching the actual boundary.
"""
from __future__ import annotations

import hashlib
import os
import sys
from collections.abc import Sequence
from pathlib import Path

_MODULE_DIRECTORY = Path(__file__).resolve().parent
if str(_MODULE_DIRECTORY) not in sys.path:
    # The child is launched as a literal program; its helpers are flat siblings.
    sys.path.insert(0, str(_MODULE_DIRECTORY))

from reference_arguments import ReferenceArguments, ReferenceInputError, parse_arguments
from reference_dependency import ReferenceDependencyError, load_dependency, select_legacy_source
from reference_restart import MARKER_NAME, RestartMarkerError

DIAGNOSTIC_PREFIX = "pal-native-reference:"
EXIT_INPUT_ERROR = 2
EXIT_RUN_ERROR = 1


def _diagnose(message: str) -> None:
    print(f"{DIAGNOSTIC_PREFIX} {message}", file=sys.stderr, flush=True)


def _verify_package(package: Path, expected: str) -> None:
    """Verify the immutable package bytes before any fixture or resident effect."""
    digest = hashlib.sha256()
    try:
        with open(package, "rb") as handle:
            for block in iter(lambda: handle.read(1 << 20), b""):
                digest.update(block)
    except OSError as error:
        raise ReferenceInputError(f"cannot read package {package}: {error}") from error
    actual = digest.hexdigest()
    if actual != expected:
        raise ReferenceInputError(
            f"package digest mismatch: expected {expected}, actual {actual}"
        )


def _resume_from_cut(arguments: ReferenceArguments) -> bool:
    """Decide whether this invocation continues a matching sealed restart cut."""
    marker = arguments.evidence_dir / MARKER_NAME
    if not marker.is_file():
        return False
    try:
        published = marker.read_text(encoding="ascii").strip()
    except OSError as error:
        raise ReferenceInputError(f"cannot read restart marker {marker}: {error}") from error
    if published != arguments.sha256:
        raise ReferenceInputError(
            "restart marker does not match the verified corpus digest"
        )
    if arguments.script != "restart":
        raise ReferenceInputError(
            "a restart-ready cut exists but this invocation is not the restart replay"
        )
    return True


def main(argv: Sequence[str]) -> int:
    """Run the selected isolated replay; ``argv`` excludes the program name.

    Required arguments identify script, wire, immutable package path and digest,
    private recovery root, evidence directory and positive capacity from
    ``EdgeConfig``. The package is verified before effects. Invalid or unsafe
    input is rejected with a diagnostic and a nonzero status. Only this
    invocation's resident, verified fixture streams and reference-origin evidence
    writer are used; there is no live fallback.

    Every selection is replayed on both wires. A restart replay publishes
    ``restart-ready.v1`` and waits for supervised termination only after both the
    real round point and its evidence cut are recoverable; the next invocation
    restores that closed writer's point without resuming the old turn. Otherwise
    all producers join and the evidence is finished before returning zero. On
    failure the incomplete evidence is aborted, resources are released and a
    nonzero status is returned.
    """
    writer = None
    streams = None
    session = None
    completed = False
    try:
        arguments = parse_arguments(argv)
        _verify_package(arguments.package, arguments.sha256)
        resume = _resume_from_cut(arguments)
        revision = None
        if "PAL_NATIVE_SINK_REFERENCE_ROOT" in os.environ:
            revision = select_legacy_source(Path(os.environ["PAL_NATIVE_SINK_REFERENCE_ROOT"]))
        corpus = load_dependency("pal_native_corpus")
        evidence_module = load_dependency("pal_native_evidence")
        # The resident assembly is heavy and has no effect on invalid input: import
        # it only once the literal configuration and the package have verified.
        from reference_endpoints import EndpointError
        from reference_evidence import EvidenceSession
        from reference_fixture import FixtureCorrelationError, FixtureStreams
        from reference_resident import LEGACY_REVISION, ReferenceRunError, ReferenceSession
        if LEGACY_REVISION != revision:
            raise ReferenceDependencyError("reference resident was loaded with another source")
        if revision is not None:
            _diagnose(f"legacy reference revision {revision}")
        from reference_schedule import ScheduleError
    except (ReferenceInputError, ReferenceDependencyError) as error:
        _diagnose(str(error))
        return EXIT_INPUT_ERROR
    try:
        view = corpus.open_fixture(
            arguments.package, arguments.script, arguments.wire, arguments.sha256
        )
        streams = FixtureStreams(view, script=arguments.script, wire=arguments.wire)
        writer = evidence_module.open_writer(
            arguments.evidence_dir,
            "reference",
            arguments.script,
            arguments.wire,
            arguments.sha256,
            resume=resume,
        )
        evidence = EvidenceSession(writer)
        session = ReferenceSession(
            arguments,
            streams,
            evidence,
            incarnation=2 if resume else 1,
            resume=resume,
        )
        status = session.run()
        completed = True
        return int(status)
    except (ReferenceInputError, ReferenceDependencyError) as error:
        _diagnose(str(error))
        return EXIT_INPUT_ERROR
    except (
        ReferenceRunError,
        EndpointError,
        FixtureCorrelationError,
        ScheduleError,
        RestartMarkerError,
    ) as error:
        _diagnose(str(error))
        return EXIT_RUN_ERROR
    except KeyboardInterrupt:
        _diagnose("interrupted")
        return EXIT_RUN_ERROR
    except BaseException as error:  # noqa: BLE001 - one diagnostic, no traceback escape
        _diagnose(f"{type(error).__name__}: {error}")
        return EXIT_RUN_ERROR
    finally:
        if writer is not None and not completed:
            try:
                writer.abort()
            except Exception:
                pass
        if session is not None:
            try:
                session.shutdown()
            except Exception:
                pass
        if streams is not None:
            try:
                streams.close()
            except Exception:
                pass


if __name__ == "__main__":  # pragma: no cover - literal child entrypoint
    raise SystemExit(main(sys.argv[1:]))
