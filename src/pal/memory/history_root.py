"""Two-segment session history authority (pal-two-segment-v3 PLAN §3, §5).

Single owner over one session's history split into:

- ``L`` — the compressible closed prefix (settled turns, closed round
  prefixes, and the summary seed after an install);
- ``R`` — the work tail (active turns, open groups, latest results).

The underlying :class:`~pal.memory.turn_ir.L1TurnStore` stays the single
physical storage (A03: no mirrored second history).  The cut is a logical
boundary over the store's ordered turns; left/right are derived views.

Compact runs follow the terminal arbitration of PLAN §5:

    RUNNING -> READY(candidate) -> COMMITTED
              |-> FAILED
              |-> CANCELLED

Exactly one terminal wins per run.  A committed install replaces only the
left side in one non-awaiting section and never assigns ``R``; a cancelled
or failed run leaves ``L`` untouched.  ``left_revision`` changes on promote
and replace-left and is *not* a fence for right-side producers; only a
session incarnation change (reset) invalidates them (I09).
"""

from __future__ import annotations

from dataclasses import field, replace
from enum import StrEnum
import time
from typing import Any, Callable, Iterable, Mapping
from uuid import uuid4

from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, ReplayEnvelope, WireShape
from pal.llm.compaction import validate_native_window
from pal.memory.compaction_candidate import CompactionCandidate
from pal.memory.turn_ir import (
    L1TurnIR,
    L1TurnState,
    L1TurnStore,
    _protocol_ids,
    left_span_stamp,
)
from pal.shared.tool_protocol import ToolResultIR
from pal.memory.native_submission import NativeDiagnosticRight, NativeSubmissionMessages, SubmissionFence
from pal.memory.history_owner import (
    HistoryOwnerFactory, HistoryOwnerState, OwnerChangeKind, OwnerReservation,
    PythonHistoryOwner, HistoryOwnerError, OwnerStatus,
)

__all__ = [
    "CutPosition",
    "LeftSnapshot",
    "CompactPhase",
    "CompactRun",
    "CompactOutcome",
    "ProducerToken",
    "HistoryRoot",
    "HistoryRootError",
    "CompactLaneBusy",
    "NoBeneficialCompaction",
    "FrozenLeftDuringCompact",
    "LeftChangedSinceCapture",
    "TerminalClosed",
    "StaleRun",
    "CandidateConflict",
    "StaleProducer",
]

SUMMARY_TURN_ID = "compact-summary"


from pal.memory.history_contracts import (
    HistoryCheckpointFacts,
    HistoryRootError,
    CompactLaneBusy,
    NoBeneficialCompaction,
    FrozenLeftDuringCompact,
    LeftChangedSinceCapture,
    TerminalClosed,
    StaleRun,
    CandidateConflict,
    StaleProducer,
    CompactPhase,
    CutPosition,
    LeftSnapshot,
    CompactRun,
    CompactRunState,
    CompactOutcome,
    ProducerToken,
    PreparedHistorySubmission,
)


def _summary_turn(text: str, payload: Mapping[str, Any] | None = None) -> L1TurnIR:
    from pal.llm.ir import TextPartIR

    return L1TurnIR(
        turn_id=SUMMARY_TURN_ID,
        messages=(
            LLMMessageIR(
                role=MessageRole.ASSISTANT,
                parts=(TextPartIR(str(text)),),
                semantic_kind="runtime_context_summary",
                metadata=dict(payload or {}),
            ),
        ),
        state=L1TurnState.SETTLED,
    )


def default_summary_builder(candidate: Any) -> L1TurnIR:
    """Render a v2-compatible summary seed from an L2Entry-like candidate."""

    if isinstance(candidate, CompactionCandidate):
        replay = candidate.native_window
        if replay is None or candidate.checkpoint is not None:
            raise ValueError("L1 installation requires one native window")
        validate_native_window(replay)
        return L1TurnIR(turn_id=SUMMARY_TURN_ID, state=L1TurnState.SETTLED, messages=(
            LLMMessageIR(role=MessageRole.ASSISTANT, replay=replay, semantic_kind="runtime_context_summary",
                         metadata=candidate.seed_metadata()),),
            metadata={"compact_retained_result_refs": list(candidate.retained_result_refs)})

    rendered = str(getattr(candidate, "rendered", "") or "").strip()
    summary = str(getattr(candidate, "summary", "") or "").strip()
    text = rendered or summary
    if not text:
        raise ValueError("summary candidate has no rendered or summary text")
    payload = getattr(candidate, "payload", None) or {}
    payload = dict(payload) if isinstance(payload, Mapping) else {}
    native = payload.pop("native_window", None)
    turn = _summary_turn(text, payload)
    if native is not None:
        replay = ReplayEnvelope(WireShape(native["wire_shape"]), native["endpoint_id"],
                                native["model_id"], native["payload"])
        validate_native_window(replay)
        turn = replace(turn, messages=(replace(turn.messages[0], parts=(), replay=replay),))
    return replace(turn, metadata={"compact_retained_result_refs": payload.get("retained_result_refs", ())})


class HistoryRoot:
    """Single-writer owner of the two-segment history (I01).

    All mutations of L or R go through this object's methods; producers
    only hold tokens and deliver events.  The wrapped store remains the
    one physical history — every existing reader keeps reading it.
    """

    def __init__(
        self,
        store: L1TurnStore | None = None,
        *,
        incarnation: str | None = None,
        owner_factory: HistoryOwnerFactory | None = None,
    ) -> None:
        self.store = store if store is not None else L1TurnStore()
        initial = HistoryOwnerState(
            str(incarnation or f"inc-{uuid4().hex[:12]}"),
            CutPosition(turn_count=0, intra_messages=0, revision=0,
                        cut_id=f"cut-{uuid4().hex[:12]}"),
            0,
        )
        self._owner = (owner_factory or PythonHistoryOwner)(initial)
        self._run: CompactRun | None = None
        self._runs: dict[str, CompactRun] = {}
        # The selected owner holds the replacement generation and cut;
        # this facade never writes a second metadata copy.

    # ------------------------------------------------------------------
    # Views (derived; the store stays the single physical fact — A03)
    # ------------------------------------------------------------------

    def _owner_state(self) -> HistoryOwnerState:
        return self._owner.read()

    @property
    def _incarnation(self) -> str:
        return self._owner_state().incarnation

    @property
    def _cut(self) -> CutPosition:
        return self._owner_state().cut

    @property
    def _left_generation(self) -> int:
        return self._owner_state().left_generation

    def _reserve_owner(self, kind: OwnerChangeKind, expected: HistoryOwnerState,
                       replacement: HistoryOwnerState, *, run_id: str = "", candidate_id: str = "") -> OwnerReservation:
        return OwnerReservation(self._owner, kind, expected, replacement,
                                run_id=run_id, candidate_id=candidate_id)

    @property
    def incarnation(self) -> str:
        return self._incarnation

    @property
    def cut(self) -> CutPosition:
        return self._cut

    @property
    def left_revision(self) -> int:
        return self._cut.revision

    @property
    def left_generation(self) -> int:
        """Count of committed left replacements (not promote moves)."""
        return self._left_generation

    @property
    def active_run(self) -> CompactRun | None:
        run = self._run
        return run if run is not None and not run.terminal else None

    @property
    def last_run(self) -> CompactRun | None:
        return self._run

    def run_record(self, run_id: str) -> CompactRun | None:
        run = self._runs.get(str(run_id or ""))
        if run is not None:
            return run
        if self._run is not None and self._run.run_id == run_id:
            return self._run
        return None

    def all_turns(self) -> tuple[L1TurnIR, ...]:
        return self.store.turns

    def _ordered_turns(self) -> list[L1TurnIR]:
        return list(self.store.turns)

    def left_contains_turn(self, turn_id: str) -> bool:
        """Identity membership in the current cut, without reading record bodies."""
        return self.store.prefix_contains_turn(turn_id, self._cut)

    def left_turns(self) -> tuple[L1TurnIR, ...]:
        return self._turns_through(self._cut)

    def _turns_through(self, cut: CutPosition) -> tuple[L1TurnIR, ...]:
        whole = self.store.read_range(0, cut.turn_count)[1] if cut.turn_count else ()
        if not cut.intra_messages:
            return whole
        prefix = self.store.read_boundary(cut.turn_count, cut.intra_messages, prefix=True)
        return (*whole, prefix) if prefix is not None else whole

    def right_turns(self, *, after: CutPosition | None = None) -> tuple[L1TurnIR, ...]:
        cut = self._cut if after is None else after
        _, tail = self.store.read_range(cut.turn_count + bool(cut.intra_messages))
        if not cut.intra_messages:
            return tail
        suffix = self.store.read_boundary(cut.turn_count, cut.intra_messages, prefix=False)
        return (suffix, *tail) if suffix is not None else tail

    def left_messages(self) -> tuple[LLMMessageIR, ...]:
        return tuple(m for t in self.left_turns() for m in t.messages)

    def capture_diagnostic_right(self) -> NativeDiagnosticRight | None:
        return self.store.capture_diagnostic_right(self._cut.turn_count, self._cut.intra_messages)

    def right_messages(self) -> tuple[LLMMessageIR, ...]:
        return tuple(m for t in self.right_turns() for m in t.messages)

    def _left_stamp(self) -> str:
        # Binds immutable left content to the owner-issued cut version
        # (review F2: content basis + cut/left version): a stale candidate
        # can never install against a different cut even if the prefix
        # content coincides (e.g. intra==len vs whole-turn coverage).
        cut = self._cut
        return left_span_stamp(self._turns_through(cut)) + f"@{cut.revision}:{cut.cut_id}"

    # ------------------------------------------------------------------
    # H02 — graceful-stop owner state (persist/restore)
    # ------------------------------------------------------------------

    def owner_state(self) -> dict[str, Any]:
        """Persistable owner state for a graceful shutdown snapshot (H02).

        The store's turns are snapshotted separately by the memory runtime
        state port; this carries only the authority facts (incarnation, cut,
        left replacement generation) plus a diagnostic record of a compact
        run that was still live at save time — such a run is abandoned, and
        a restored process never resumes or re-runs it.
        """

        stamp, abandoned = self.checkpoint_facts()
        incarnation, cut_id, whole, intra, revision, generation = stamp
        return {
            "incarnation": incarnation,
            "left_generation": int(generation),
            "cut": {
                "turn_count": int(whole),
                "intra_messages": int(intra),
                "revision": int(revision),
                "cut_id": str(cut_id),
            },
            "abandoned_run": ({"run_id": abandoned[0], "phase": abandoned[1]} if abandoned else None),
        }

    def checkpoint_facts(self) -> HistoryCheckpointFacts:
        active = self.active_run
        stamp = self._owner.checkpoint_stamp()
        abandoned = (active.run_id, active.phase.value) if active is not None else None
        return stamp, abandoned

    def restore_owner_state(
        self,
        *,
        incarnation: str,
        cut: CutPosition,
        left_generation: int,
    ) -> None:
        """Reinstate persisted owner state over the already-restored store.

        The wrapped store must already hold the persisted turns; the cut is
        validated against them so a corrupted snapshot fails closed (only a
        complete old or new root is ever visible — never a half-installed
        one).  Run bookkeeping is never restored: a run that was live at
        save time was abandoned, and this process starts with a free lane.
        """

        if self.active_run is not None:
            raise HistoryRootError(
                "cannot restore owner state while a compact run is live",
                incarnation=self._incarnation,
            )
        identity = str(incarnation or "").strip()
        cut_identity = str(getattr(cut, "cut_id", "") or "").strip()
        if not identity or not cut_identity:
            raise HistoryRootError(
                "restored owner state is missing identity fields",
                incarnation=identity,
                cut_id=cut_identity,
            )
        turn_count = int(getattr(cut, "turn_count", -1))
        intra_messages = int(getattr(cut, "intra_messages", -1))
        revision = int(getattr(cut, "revision", -1))
        generation = int(left_generation)
        if min(turn_count, intra_messages, revision, generation) < 0:
            raise HistoryRootError(
                "restored owner state has negative counters",
                turn_count=turn_count,
                intra_messages=intra_messages,
                revision=revision,
                left_generation=generation,
            )
        total, boundary_messages = self.store.restored_cut_extent(turn_count, bool(intra_messages))
        if turn_count > total:
            raise HistoryRootError(
                "restored cut exceeds the restored history",
                turn_count=turn_count,
                turn_total=total,
            )
        if intra_messages:
            if turn_count >= total:
                raise HistoryRootError(
                    "restored intra cut has no boundary turn",
                    turn_count=turn_count,
                    turn_total=total,
                )
            if intra_messages > boundary_messages:
                raise HistoryRootError(
                    "restored intra cut splits messages that never existed",
                    intra_messages=intra_messages,
                    boundary_messages=boundary_messages,
                )
        replacement = HistoryOwnerState(identity, CutPosition(
            turn_count=turn_count,
            intra_messages=intra_messages,
            revision=revision,
            cut_id=cut_identity,
        ), generation)
        with self._reserve_owner(OwnerChangeKind.RESTORE, self._owner_state(), replacement) as reservation:
            reservation.publish()


    # ------------------------------------------------------------------
    # R production — owner-only writes (§3.2)
    # ------------------------------------------------------------------

    def producer_token(self, turn_id: str) -> ProducerToken:
        return ProducerToken(incarnation=self._incarnation, turn_id=str(turn_id))

    def begin_right_turn(self, turn_id: str, *, user_text: str = "",
                         user_message: LLMMessageIR | None = None,
                         metadata: Mapping[str, Any] | None = None) -> L1TurnIR:
        turn = self.store.begin(str(turn_id), user_text=user_text,
                                user_message=user_message, metadata=metadata)
        return turn

    def stream_right_assistant(self, turn_id: str, message: LLMMessageIR) -> None:
        self.store.stream_assistant(str(turn_id), message)

    def append_right_tool_result(self, token: ProducerToken, result: ToolResultIR) -> L1TurnIR:
        self._require_incarnation(token)
        turn = self.store.require_active(token.turn_id)
        updated = turn.append_tool_result(result)
        self.store.replace(updated)
        return updated

    def append_right_user(self, turn_id: str, message: LLMMessageIR) -> L1TurnIR:
        turn = self.store.require_active(str(turn_id))
        updated = turn.append(message)
        self.store.replace(updated)
        return updated

    def boundary_keep_prefix(self, turn_id: str) -> int:
        """Intra-cut message count ``turn_id`` must freeze at settlement (F2)."""

        if self._cut.intra_messages <= 0:
            return 0
        if self.store.turn_identity_at(self._cut.turn_count) == str(turn_id):
            return self._cut.intra_messages
        return 0

    def settle_right_turn(self, turn_id: str) -> L1TurnIR:
        turn = self.store.require_active(str(turn_id))
        updated = turn.settle(keep_prefix=self.boundary_keep_prefix(turn_id))
        self.store.replace(updated)
        return updated

    def interrupt_right_turn(self, turn_id: str, *, reason: str = "") -> L1TurnIR:
        turn = self.store.require_active(str(turn_id))
        updated = turn.interrupt(reason=reason)
        self.store.replace(updated)
        return updated

    def _require_incarnation(self, token: ProducerToken) -> None:
        if token.incarnation != self._incarnation:
            raise StaleProducer(
                "producer token belongs to an earlier session incarnation",
                token_incarnation=token.incarnation,
                current_incarnation=self._incarnation,
                turn_id=token.turn_id,
            )

    # ------------------------------------------------------------------
    # Promote — cut movement at request boundaries only (§3.3)
    # ------------------------------------------------------------------

    @staticmethod
    def _submission_fence(owner: HistoryOwnerState) -> SubmissionFence:
        cut = owner.cut
        return owner.incarnation, cut.cut_id, cut.revision, cut.turn_count, cut.intra_messages

    def prepare_submission(self, message_ids: Iterable[str]) -> PreparedHistorySubmission:
        """Capture the closed input prefix without moving the cut."""
        if self.active_run is not None:
            raise FrozenLeftDuringCompact("cannot submit during compaction")
        available = frozenset(message_ids)
        owner = self._owner_state()
        selected = self.store.prepare_native_submission(self._submission_fence(owner), available)
        if selected is not None:
            return PreparedHistorySubmission(
                owner.incarnation, owner.cut, CutPosition(selected.target_whole, selected.target_intra),
                selected.messages, selected.required_ids,
            )
        whole, intra = owner.cut.turn_count, owner.cut.intra_messages
        _, turns = self.store.read_range(whole)
        captured: list[LLMMessageIR] = []
        required: set[str] = set()
        for index, turn in enumerate(turns, start=whole):
            start = intra if index == whole else 0
            limit = len(turn.messages)
            for offset in range(start, limit):
                message = turn.messages[offset]
                if message.state != MessageState.COMPLETE or (
                    message.message_id not in available
                    and message.semantic_kind != "pal_prompt_context"
                ):
                    limit = offset
                    break
            while limit > start:
                calls, results = _protocol_ids(turn.messages[:limit])
                if calls == results:
                    break
                limit -= 1
            selected = turn.messages[start:limit]
            captured.extend(selected)
            required.update(m.message_id for m in selected if m.message_id in available)
            if limit == len(turn.messages) and turn.state != L1TurnState.ACTIVE:
                whole, intra = index + 1, 0
            else:
                whole, intra = index, limit
                break
        return PreparedHistorySubmission(
            owner.incarnation, owner.cut,
            CutPosition(whole, intra), tuple(captured), frozenset(required),
        )

    def _closed_prefix_between(
        self, start: CutPosition, target: CutPosition,
    ) -> tuple[LLMMessageIR, ...] | None:
        """Validate exact physical extent of a submission promotion.

        A prepared value is not authority to claim a different cut. Inspect
        only the advancing turn range (including the closed boundary
        protocol), never reserialize the frozen history.
        """
        old_pos = (start.turn_count, start.intra_messages)
        new_pos = (target.turn_count, target.intra_messages)
        if min(*old_pos, *new_pos) < 0 or new_pos <= old_pos:
            return None
        total, turns = self.store.read_range(start.turn_count, target.turn_count + 1)
        for whole, intra in (old_pos, new_pos):
            if whole > total or (whole == total and intra):
                return None
            if intra and intra > len(turns[whole - start.turn_count].messages):
                return None
        selected: list[LLMMessageIR] = []
        for index, turn in enumerate(turns, start=start.turn_count):
            begin = start.intra_messages if index == start.turn_count else 0
            end = target.intra_messages if index == target.turn_count else len(turn.messages)
            if index < target.turn_count and turn.state is L1TurnState.ACTIVE:
                return None
            if end < begin:
                return None
            if end == begin:
                continue
            if any(message.state is not MessageState.COMPLETE for message in turn.messages[begin:end]):
                return None
            calls, results = _protocol_ids(turn.messages[:end])
            if calls != results:
                return None
            selected.extend(turn.messages[begin:end])
        return tuple(selected)

    def commit_submission(self, prepared: PreparedHistorySubmission, message_ids: Iterable[str]) -> bool:
        """Freeze only the captured prefix after transport admission."""
        owner = self._owner_state()
        accepted = frozenset(message_ids)
        if (prepared.incarnation != owner.incarnation or prepared.cut != owner.cut
                or self.active_run is not None
                or not prepared.required_ids.issubset(accepted)):
            return False
        if not prepared.messages:
            return False
        if isinstance(prepared.messages, NativeSubmissionMessages):
            if not self.store.validate_native_submission(
                    prepared.messages, self._submission_fence(owner),
                    prepared.target.turn_count, prepared.target.intra_messages, tuple(accepted & prepared.required_ids)):
                return False
        else:
            current = self._closed_prefix_between(owner.cut, prepared.target)
            if current != prepared.messages or any(
                    message.message_id not in accepted and message.semantic_kind != "pal_prompt_context"
                    for message in prepared.messages):
                return False
        candidate = owner.cut.advanced(
            turn_count=prepared.target.turn_count,
            intra_messages=prepared.target.intra_messages,
        )
        try:
            with self._reserve_owner(OwnerChangeKind.PROMOTE, owner, replace(owner, cut=candidate)) as reservation:
                reservation.publish()
        except HistoryOwnerError as exc:
            if exc.status in (OwnerStatus.STALE, OwnerStatus.BUSY):
                return False
            raise
        return True

    def promotable_turn_count(self, *, include_active: bool = False) -> tuple[int, int]:
        """Return (whole_turns, intra_messages) promotable under the cut rules."""

        cut = self._cut
        run = self.active_run
        if run is not None:
            raise FrozenLeftDuringCompact(
                "the cut is frozen while a compact run is live",
                run_id=run.run_id,
                cut_id=cut.cut_id,
            )
        selected = self.store.native_promotable(cut.turn_count, cut.intra_messages, include_active)
        if selected is not None:
            return selected
        turns = self._ordered_turns()
        whole = cut.turn_count
        intra = cut.intra_messages
        count, moved_intra = whole, 0
        if intra:
            boundary = turns[whole] if whole < len(turns) else None
            if boundary is None:
                return whole, intra  # defensive: stale cut against a shrunken store
            if boundary.state == L1TurnState.ACTIVE:
                if not include_active:
                    return whole, intra
                extended = self._closed_prefix_length(boundary)
                return (whole, extended) if extended > intra else (whole, intra)
            # Boundary turn closed since the last promote: it becomes wholly L.
            count = whole + 1
        index = count
        while index < len(turns):
            turn = turns[index]
            if turn.state == L1TurnState.ACTIVE:
                if not include_active:
                    break
                prefix_len = self._closed_prefix_length(turn)
                if prefix_len <= 0:
                    break
                moved_intra = prefix_len
                break
            count = index + 1
            index += 1
        return count, moved_intra

    @staticmethod
    def _closed_prefix_length(turn: L1TurnIR) -> int:
        """Length of the longest closed-group message prefix (I03).

        A closed group is protocol-complete AND answered: a trailing
        user-role message is the pending work tail awaiting its response —
        it stays on the right (PLAN §3.3: keep the newest work tail), never
        promotes into L just because no tool call is dangling.
        """

        messages = turn.messages
        limit = len(messages)
        for index, message in enumerate(messages):
            if message.state in {MessageState.IN_PROGRESS, MessageState.INCOMPLETE}:
                limit = index
                break
        best = 0
        for size in range(limit, 0, -1):
            calls, results = _protocol_ids(messages[:size])
            if calls == results:
                best = size
                break
        while best > 0 and messages[best - 1].role == MessageRole.USER:
            best -= 1
        return best

    def promote(
        self,
        *,
        include_active: bool = False,
        budget_guard: Callable[[CutPosition], bool] | None = None,
    ) -> CutPosition:
        """Advance the cut over closed history at a request boundary.

        ``budget_guard`` receives the *candidate* cut and may veto the move
        (L03: never promote the growth-driving tail just to compact it).
        """

        owner = self._owner_state()
        whole, intra = self.promotable_turn_count(include_active=include_active)
        if whole == owner.cut.turn_count and intra == owner.cut.intra_messages:
            return owner.cut
        candidate = owner.cut.advanced(turn_count=whole, intra_messages=intra)
        if budget_guard is not None:
            # Preserve the exact range whose budget was evaluated; a
            # reentrant guard may not silently replace that content.
            first = owner.cut.turn_count
            last = candidate.turn_count + bool(candidate.intra_messages)
            _, captured = self.store.read_range(first, last)
            if not budget_guard(candidate):
                return self._cut
            if owner == self._owner_state() and self.store.read_range(first, last)[1] != captured:
                raise HistoryRootError("promotion source changed during budget guard")
        if self.active_run is not None:
            raise FrozenLeftDuringCompact("the cut became frozen before promotion")
        with self._reserve_owner(OwnerChangeKind.PROMOTE, owner, replace(owner, cut=candidate)) as reservation:
            # An advancing intra-turn position ends within the complete
            # message prefix. A reentrant budget guard has already had its
            # source checked above. Only the cut changes at publication.
            reservation.publish()
        return self._cut

    # ------------------------------------------------------------------
    # Compact runs — open, ready, terminal arbitration (§5)
    # ------------------------------------------------------------------

    def begin_compact(
        self,
        run_id: str,
        *,
        reason: str,
        parent_turn_id: str = "",
        deadline_at: float | None = None,
        include_completed_tail: bool = False,
        allow_summary: bool = False,
    ) -> LeftSnapshot:
        key = str(run_id or "").strip()
        if not key:
            raise HistoryRootError("run_id must be non-empty")
        if key in self._runs or (self._run is not None and self._run.run_id == key):
            raise HistoryRootError("run_id already used; tokens are never recycled", run_id=key)
        live = self.active_run
        if live is not None:
            raise CompactLaneBusy(
                "another compact run is live",
                active_run_id=live.run_id,
                requested_run_id=key,
            )
        owner = self._owner_state()
        captured_cut = owner.cut
        if include_completed_tail:
            whole, intra = self.promotable_turn_count(include_active=True)
            captured_cut = replace(owner.cut, turn_count=whole, intra_messages=intra)
        snapshot = self._open_snapshot(key, captured_cut, allow_summary=allow_summary)
        run = CompactRun(
            run_id=key,
            reason=str(reason or "unspecified"),
            parent_turn_id=str(parent_turn_id or "").strip(),
            snapshot=snapshot,
            _read_state=self._owner.read_run,
            deadline_at=deadline_at,
        )
        self._owner.open_run(key, owner)
        self._run = run
        return snapshot

    def restrict_compaction_to_left(self, run_id: str) -> LeftSnapshot:
        """Narrow the prospective capture to L, or a shorter complete prefix when L is a seed."""
        run = self._require_current_run(run_id)
        if run.phase != CompactPhase.RUNNING or not self._snapshot_unchanged(run.snapshot):
            raise StaleRun("captured history changed before source selection", run_id=run_id)
        cut = self._cut
        proof = run.snapshot.native_span
        restriction = self.store.restrict_compact_cut(proof, cut.turn_count, cut.intra_messages) if proof is not None else None
        if restriction is not None:
            if restriction.position is None:
                raise NoBeneficialCompaction("no smaller complete source fits the standard tier", run_id=run_id)
            whole, intra = restriction.position
            cut = replace(cut, turn_count=whole, intra_messages=intra)
            run.snapshot = self._open_snapshot(run_id, cut, allow_summary=True)
            return run.snapshot
        turns = self._turns_through(cut)
        if not turns or all(self._is_summary_only(turn) for turn in turns):
            # A first compact can have only a seed in L. Try a smaller
            # complete prefix of the captured R, never an open tool group.
            candidates = []
            for i, turn in enumerate(run.snapshot.turns):
                if self._is_summary_only(turn):
                    continue
                calls, results = set(), set()
                for n, message in enumerate(turn.messages, 1):
                    if message.state in {MessageState.IN_PROGRESS, MessageState.INCOMPLETE}:
                        break
                    added_calls, added_results = _protocol_ids((message,))
                    calls.update(added_calls)
                    results.update(added_results)
                    if calls != results or message.role not in {MessageRole.ASSISTANT, MessageRole.TOOL}:
                        continue
                    pos = (i + 1, 0) if i < run.snapshot.cut.turn_count and n == len(turn.messages) else (i, n)
                    if (cut.turn_count, cut.intra_messages) < pos < (run.snapshot.cut.turn_count, run.snapshot.cut.intra_messages):
                        candidates.append(pos)
            if not candidates:
                raise NoBeneficialCompaction("no smaller complete source fits the standard tier", run_id=run_id)
            whole, intra = candidates[len(candidates) // 2]
            cut = replace(cut, turn_count=whole, intra_messages=intra)
            turns = self._turns_through(cut)
        run.snapshot = self._capture_snapshot(run_id, cut, turns)
        return run.snapshot

    def _open_snapshot(self, run_id: str, cut: CutPosition, *, allow_summary: bool) -> LeftSnapshot:
        count = cut.turn_count + bool(cut.intra_messages)
        if not count:
            raise NoBeneficialCompaction("left is empty; nothing to compact", run_id=run_id)
        source = self.store.capture_frozen_source(cut.turn_count, cut.intra_messages, f"@{cut.revision}:{cut.cut_id}")
        if source is not None:
            if allow_summary or not source.summary_only:
                return LeftSnapshot(run_id, cut, source, source.proof.stamp, source.proof)
        else:
            turns = self._turns_through(cut)
            if not turns:
                raise NoBeneficialCompaction("left is empty; nothing to compact", run_id=run_id)
            if allow_summary or not all(self._is_summary_only(turn) for turn in turns):
                return self._capture_snapshot(run_id, cut, turns)
            count = len(turns)
        raise NoBeneficialCompaction("left is already the minimal summary seed", run_id=run_id, left_turn_count=count)

    def _capture_snapshot(self, run_id: str, cut: CutPosition, turns: tuple[L1TurnIR, ...]) -> LeftSnapshot:
        current = self._cut
        # Use the captured value once for the existing diagnostic stamp. The
        # native proof pins exactly this span on the same owner loop.
        stamp = left_span_stamp(turns) + f"@{current.revision}:{current.cut_id}"
        proof = self.store.capture_frozen_span(cut.turn_count, cut.intra_messages, stamp)
        return LeftSnapshot(run_id, cut, turns, stamp, proof)

    def _snapshot_unchanged(self, snapshot: LeftSnapshot) -> bool:
        proof = snapshot.native_span
        if proof is None:
            return self._snapshot_stamp(snapshot.cut) == snapshot.stamp
        current = self._cut
        if (current.revision != snapshot.cut.revision or current.cut_id != snapshot.cut.cut_id
                or proof.stamp != snapshot.stamp
                or (proof.whole, proof.intra) != (snapshot.cut.turn_count, snapshot.cut.intra_messages)):
            return False
        return self.store.validate_frozen_span(proof)

    def _snapshot_stamp(self, cut: CutPosition) -> str:
        current = self._cut
        return left_span_stamp(self._turns_through(cut)) + f"@{current.revision}:{current.cut_id}"

    @staticmethod
    def _is_summary_only(turn: L1TurnIR) -> bool:
        return bool(turn.messages) and all(
            message.semantic_kind == "runtime_context_summary"
            for message in turn.messages
        )

    def _require_current_run(self, run_id: str) -> CompactRun:
        key = str(run_id or "")
        recorded = self._runs.get(key)
        if recorded is not None:
            raise TerminalClosed(
                f"run {key} is already terminal ({recorded.phase.value})",
                run_id=key,
                phase=recorded.phase.value,
                winner=recorded.winner,
            )
        run = self._run
        if run is None or run.run_id != key:
            raise StaleRun("not the current compact run", run_id=key,
                           current_run_id=run.run_id if run else "")
        return run

    def mark_ready(self, run_id: str, candidate: Any, *, candidate_id: str = "") -> None:
        run = self._require_current_run(run_id)
        if run.phase is CompactPhase.READY:
            raise CandidateConflict(
                "a candidate already holds this run's READY slot",
                run_id=run.run_id,
                accepted_candidate_id=run.candidate_id,
                rejected_candidate_id=str(candidate_id or ""),
            )
        if run.phase is not CompactPhase.RUNNING:
            raise TerminalClosed(
                f"run {run.run_id} is already terminal ({run.phase.value})",
                run_id=run.run_id,
                phase=run.phase.value,
                winner=run.winner,
            )
        self._owner.ready_run(run.run_id, str(candidate_id or ""))
        run.candidate = candidate

    def _retire_run(self, run: CompactRun, state: CompactRunState) -> None:
        """Store a terminal record without pinning retired content (F5).

        The archive keeps identity, cut/stamp, candidate id, and committed
        revision — enough for replayed outcomes and duplicate-delivery
        arbitration — and releases the captured left turns and the candidate
        object so compacted history can actually be collected.
        """

        run._seal_terminal(state)
        self._runs[run.run_id] = run
        run.snapshot = LeftSnapshot(
            run_id=run.snapshot.run_id,
            cut=run.snapshot.cut,
            turns=(),
            stamp=run.snapshot.stamp,
        )
        run.candidate = None

    def close_run(
        self, run_id: str, *, cancelled: bool, reason: str = ""
    ) -> CompactOutcome | None:
        """Idempotent terminal close for one operation handle (review R2-b).

        Acts only while ``run_id`` is still the live current run.  A run
        that already reached a terminal state returns its recorded outcome;
        a run this root no longer knows (retired by reset, or superseded by
        a newer run) returns None — a vanished run is terminal by
        construction, and a late cleanup must not raise StaleRun out of its
        own finally path or disturb whatever run now owns the lane.
        """

        key = str(run_id or "")
        recorded = self._runs.get(key)
        if recorded is not None:
            left_revision = (
                int(recorded.committed_left_revision)
                if recorded.committed_left_revision is not None
                else self._cut.revision
            )
            return CompactOutcome(
                run_id=key,
                status=recorded.phase.value,
                left_revision=left_revision,
                replayed=True,
                detail=recorded.terminal_detail,
            )
        run = self._run
        if run is None or run.run_id != key:
            return None
        if run.terminal:
            return CompactOutcome(
                run_id=key,
                status=run.phase.value,
                left_revision=self._cut.revision,
                replayed=True,
                detail=run.terminal_detail,
            )
        if cancelled:
            return self.cancel(key, reason=reason or "cancelled")
        return self.fail(key, reason=reason or "failed")

    def cancel(self, run_id: str, *, reason: str = "") -> CompactOutcome:
        key = str(run_id or "")
        recorded = self._runs.get(key)
        if recorded is not None:
            return CompactOutcome(
                run_id=key,
                status=recorded.phase.value,
                left_revision=self._cut.revision,
                replayed=True,
                detail=recorded.terminal_detail,
            )
        run = self._require_current_run(key)
        if run.phase.terminal:  # pragma: no cover - defensive
            raise TerminalClosed("run already terminal", run_id=key,
                                 phase=run.phase.value, winner=run.winner)
        detail = str(reason or "cancelled")
        self._owner.close_run(key, cancelled=True)
        run.terminal_detail = detail
        self._retire_run(run, self._owner.read_run(key))
        return CompactOutcome(
            run_id=key,
            status="cancelled",
            left_revision=self._cut.revision,
            detail=run.terminal_detail,
        )

    def fail(self, run_id: str, *, reason: str = "") -> CompactOutcome:
        key = str(run_id or "")
        recorded = self._runs.get(key)
        if recorded is not None:
            return CompactOutcome(
                run_id=key,
                status=recorded.phase.value,
                left_revision=self._cut.revision,
                replayed=True,
                detail=recorded.terminal_detail,
            )
        run = self._require_current_run(key)
        detail = str(reason or "failed")
        self._owner.close_run(key, cancelled=False)
        run.terminal_detail = detail
        self._retire_run(run, self._owner.read_run(key))
        return CompactOutcome(
            run_id=key,
            status="failed",
            left_revision=self._cut.revision,
            detail=run.terminal_detail,
        )

    def expire_deadline(self, now: float) -> CompactOutcome | None:
        """Fail the live run if its absolute deadline passed (F17, X08)."""

        run = self.active_run
        if run is None or run.deadline_at is None or now < run.deadline_at:
            return None
        return self.fail(run.run_id, reason="deadline")

    def commit(
        self,
        run_id: str,
        *,
        build_summary_turn: Callable[[Any], L1TurnIR] = default_summary_builder,
    ) -> CompactOutcome:
        key = str(run_id or "")
        recorded = self._runs.get(key)
        if recorded is not None:
            if recorded.phase is CompactPhase.COMMITTED:
                return CompactOutcome(
                    run_id=key,
                    status="committed",
                    left_revision=int(recorded.committed_left_revision or 0),
                    seed_turn_id=SUMMARY_TURN_ID,
                    replayed=True,
                )
            raise TerminalClosed(
                f"run {key} ended as {recorded.phase.value}; a late completion "
                "cannot install",
                run_id=key,
                phase=recorded.phase.value,
                winner=recorded.winner,
            )
        run = self._require_current_run(key)
        if run.phase is not CompactPhase.READY:
            raise HistoryRootError(
                "commit requires a validated READY candidate",
                run_id=key,
                phase=run.phase.value,
            )
        if run.deadline_at is not None and time.monotonic() >= float(run.deadline_at):
            # F1/N03: an expired run loses commit eligibility; the terminal
            # record is the sweep, and no second claimant is needed.  `>=`
            # matches expire_deadline's expiry semantics.
            self.fail(key, reason="deadline")
            raise HistoryRootError(
                "compact run deadline expired before commit",
                run_id=key,
                phase="failed",
            )
        # ---- local construction first; anything below may throw without
        # touching the root (I08 / C05).
        seed_turn = build_summary_turn(run.candidate)
        if not isinstance(seed_turn, L1TurnIR) or not seed_turn.messages:
            raise HistoryRootError("summary builder must return a non-empty L1TurnIR",
                                   run_id=key)
        if not self._snapshot_unchanged(run.snapshot):
            raise LeftChangedSinceCapture(
                "left changed since capture",
                run_id=key,
                expected_stamp=run.snapshot.stamp,
                actual_stamp=self._snapshot_stamp(run.snapshot.cut),
            )
        captured = run.snapshot
        native_install = self.store.native_compact_install_available(seed_turn, captured.native_span)
        right = () if native_install else self._physical_right_for_install(captured.cut)
        # ---- final admission, immediately before the non-awaiting publish
        # (review N1-R3): all expensive local construction is complete; the
        # run must still be ours and READY, the captured left identity must
        # still match, and the absolute deadline must not have passed.
        # A deadline crossed after a linearized success never rolls it back.
        current = self._require_current_run(key)
        if current is not run or current.phase is not CompactPhase.READY:
            raise HistoryRootError(
                "run lost commit eligibility during construction",
                run_id=key,
                phase=current.phase.value,
            )
        if not self._snapshot_unchanged(run.snapshot):
            raise LeftChangedSinceCapture(
                "left changed since capture",
                run_id=key,
                expected_stamp=run.snapshot.stamp,
                actual_stamp=self._snapshot_stamp(run.snapshot.cut),
            )
        if run.deadline_at is not None and time.monotonic() >= float(run.deadline_at):
            self.fail(key, reason="deadline")
            raise HistoryRootError(
                "compact run deadline expired before publish",
                run_id=key,
                phase="failed",
            )
        # Prepare native metadata before touching the physical history.
        # The store validates first, then publishes its records and the
        # reserved cut in one non-awaiting section before ownership listeners.
        owner = self._owner_state()
        candidate = CutPosition(
            turn_count=1, intra_messages=0, revision=owner.cut.revision + 1,
            cut_id=f"cut-{uuid4().hex[:12]}",
        )
        target = replace(owner, cut=candidate, left_generation=owner.left_generation + 1)

        def before_publish() -> None:
            current = self._require_current_run(key)
            if current is not run or current.phase is not CompactPhase.READY or run.snapshot is not captured:
                raise HistoryRootError("run lost commit eligibility before publication", run_id=key)
            if not self._snapshot_unchanged(run.snapshot):
                raise LeftChangedSinceCapture("left changed before publication", run_id=key)
            if run.deadline_at is not None and time.monotonic() >= float(run.deadline_at):
                self.fail(key, reason="deadline")
                raise HistoryRootError("compact run deadline expired before publication", run_id=key, phase="failed")
            reservation.check_publish()

        with self._reserve_owner(OwnerChangeKind.INSTALL, owner, target,
                                 run_id=key, candidate_id=run.candidate_id) as reservation:
            def after_publish() -> None:
                reservation.publish()
                self._retire_run(run, self._owner.read_run(key))
            if native_install:
                proof = captured.native_span
                if proof is None:
                    raise HistoryRootError("selected native compact proof missing", run_id=key)
                self.store.install_native_compact(seed_turn, proof, before_publish=before_publish, after_publish=after_publish)
            else:
                self.store.replace_all([seed_turn, *right], before_publish=before_publish,
                                       after_publish=after_publish)
        return CompactOutcome(
            run_id=key,
            status="committed",
            left_revision=self._cut.revision,
            seed_turn_id=SUMMARY_TURN_ID,
        )

    def _physical_right_for_install(self, cut: CutPosition | None = None) -> tuple[L1TurnIR, ...]:
        """Materialize the install-time right side (I05: R content preserved).

        A boundary turn whose closed prefix moved into L keeps its identity
        as a revision-advanced record holding exactly its suffix (or an
        empty ACTIVE remainder when everything was promoted) so later
        rounds of the same logical turn keep a home (I15).

        A turn with a live streaming round contributes its round-aware
        current content (streamed bytes are never dropped); the round
        re-anchors onto the fresh record with its next fragment.  This is
        what lets commit coexist with still-pending authorized tool groups
        (F04) instead of refusing them.
        """

        cut = cut or self._cut
        turns = self._ordered_turns()
        folded: set[str] = set()
        if not cut.intra_messages:
            tail = list(turns[cut.turn_count:])
        else:
            boundary = turns[cut.turn_count]
            current = self.store.get(boundary.turn_id) or boundary
            remainder = replace(
                current,
                messages=current.messages[cut.intra_messages:],
                revision=current.revision + 1,
            )
            tail = [remainder, *turns[cut.turn_count + 1:]]
            folded.add(boundary.turn_id)
        physical: list[L1TurnIR] = []
        for turn in tail:
            if turn.turn_id not in folded and self.store.has_open_round(turn.turn_id):
                snapshot = self.store.get(turn.turn_id) or turn
                turn = replace(snapshot, revision=snapshot.revision + 1)
            physical.append(turn)
        return tuple(physical)

    # ------------------------------------------------------------------
    # Interrupt arbitration (§5.1)
    # ------------------------------------------------------------------

    def interrupt_compaction_for_turn(self, turn_id: str) -> str:
        """Arbitrate /interrupt against the live compact run.

        Returns ``"cancelled"`` when the run belonged to this turn and had
        not committed, ``"committed"`` when install already won, and
        ``"no_active_turn"`` otherwise (idle manual compaction is not a
        turn and is never fake-cancelled — X03).
        """

        run = self.active_run or self._run
        if run is None:
            return "no_active_turn"
        if run.parent_turn_id and run.parent_turn_id == str(turn_id):
            if run.phase is CompactPhase.COMMITTED:
                return "committed"
            self.cancel(run.run_id, reason="interrupt")
            return "cancelled"
        return "no_active_turn"

    # ------------------------------------------------------------------
    # Reset (§5.3)
    # ------------------------------------------------------------------

    def reset(self) -> str:
        """Invalidate the live run, clear history, and roll the incarnation."""

        current_run = self._run
        owner = self._owner_state()
        replacement = HistoryOwnerState(
            f"inc-{uuid4().hex[:12]}",
            CutPosition(turn_count=0, intra_messages=0, revision=0, cut_id=f"cut-{uuid4().hex[:12]}"),
            0,
        )
        with self._reserve_owner(OwnerChangeKind.RESET, owner, replacement) as reservation:
            def before_publish() -> None:
                if self._run is not current_run:
                    raise HistoryRootError("compact lane changed during reset preparation")
                reservation.check_publish()
            def after_publish() -> None:
                retired = reservation.publish()
                run = self._run
                self._run = None
                self._runs.clear()
                if retired is not None:
                    if run is None:
                        raise HistoryRootError("reset returned a run without payload")
                    run.terminal_detail = "reset"
                    # Seal the authoritative reset disposition before releasing
                    # any Python payload that could invoke finalizers.
                    run._seal_terminal(retired)
                    run.snapshot = replace(run.snapshot, turns=(), native_span=None)
                    run.candidate = None
            self.store.replace_all((), before_publish=before_publish, after_publish=after_publish)
        return replacement.incarnation
