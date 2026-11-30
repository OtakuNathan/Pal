"""Logical records of one verified offline fixture slice, for BOTH sessions.

TypedDict field names are the exact required record keys; keys not declared for
that variant are invalid. This is the public view, not a prescribed disk encoding.
Order of records, JSON members/arrays, wire bytes and string IDs is significant.
All ordinals below are positive integers (not bool). Incarnation 1 is the fresh
run, 2 the restored run; counters scoped to an incarnation restart at one.
Verify package SHA-256, selection, schema, discriminants, ordering and static
correlations before exposing inputs. Missing or malformed input raises a
diagnostic exception, never EOF, regeneration or live fallback. At use, an
unexpected actual request, ID or gate sequence fails the replay: never serve a
neighboring record, repeat an effect, or treat fixture data as observed evidence.

For restart on either wire, incarnation 1 supplies the admitted turn's first
request group and its ordered tool bodies. The cut is accepted_round_saved,
before a continuation send or terminal reply. Incarnation 2 is restore-only:
no fresh ingress, provider frames, tool responses or transport responses.
A restart slice with orphan rows for a post-cut send or reply is invalid; do
not skip such rows to make an incorrect package compare successfully.
"""
from collections.abc import Iterator
from pathlib import Path
from typing import Literal, TypeAlias, TypedDict, overload

JSON: TypeAlias = None | bool | int | float | str | list['JSON'] | dict[str, 'JSON']
Stream: TypeAlias = Literal['ingress', 'tool_schemas', 'provider_frames',
                            'tool_responses', 'transport_responses', 'schedule']
# Exact C++ enumerator spellings; no case folding, aliases or integer tags.
ReplayName: TypeAlias = Literal['ordinary', 'priority_and_barriers', 'stale_teardown',
                                'stop_before_accept', 'stop_after_accept', 'restart',
                                'revoked_tool', 'outbox_rejection', 'remote_failure',
                                'transport_loss', 'long_history']
WireName: TypeAlias = Literal['openai_completion', 'anthropic_messages']
GateName: TypeAlias = Literal['model_stream_open', 'first_tool_in_flight',
                              'accepted_round_saved', 'delivery_pending']
FaultName: TypeAlias = Literal['schema', 'stale', 'unavailable', 'revoked', 'cancelled',
                               'outbox_rejected', 'closure_pending', 'transport', 'unsupported']

class IngressRecord(TypedDict):
    # Same fields and order of envelopes as fixture_input(corpus, zero_based_index).
    message_id: str
    text: str
    binding: str

class ToolSchemaRecord(TypedDict):
    # pal.shared.tool_protocol.ToolDefinitionIR, in published tool order.
    # description is the verbatim provider-visible text, not a structured
    # publication template. Preserve it and input_schema member order.
    name: str
    description: str
    input_schema: dict[str, JSON]

class ProviderFrame(TypedDict):
    incarnation: int
    request: int  # ordinal of the actual offline model send across ALL turns in this incarnation
    frame: int    # consecutive from one within (incarnation, request)
    payload: bytes | JSON  # exact wire bytes, or ordered JSON for a structured codec frame
    last: bool

# Each request group is contiguous, in send order with exactly one last=True on
# its final frame. Dispatch only the group matching the actual send; a subsequent
# round uses the next request ordinal, not a reset to frame one of an old request.
# An interrupted stream may discard its remaining frames, never lend them forward.

class ToolReturn(TypedDict):
    incarnation: int
    call_id: str
    outcome: Literal['return']
    value: JSON   # offline handler output, not an L1 result fabricated by the reader

class ToolError(TypedDict):
    incarnation: int
    call_id: str
    outcome: Literal['error']
    error_code: str
    message: str

# Key is (incarnation, call_id): exact nonempty ID from the accepted provider
# call, unique per incarnation. Keep the authored wire IDs (e.g. call_1/call_2
# on openai_completion, toolu_01/toolu_02 on anthropic_messages); do not alias
# them across wires. Consume at most once, in authorized batch order. A loss
# at tool_after_issue precedes body-response consumption: no row for a lost
# confirmation on that path. Missing a required body otherwise fails the run.
# Revocation, a discarded draft or restore is not issue.
# A handler error follows ordinary tool-domain settlement, not transport loss.
ToolResponse: TypeAlias = ToolReturn | ToolError

class DeliverySuccess(TypedDict):
    incarnation: int
    reply_id: str
    outcome: Literal['delivered']

class DeliveryFailure(TypedDict):
    incarnation: int
    reply_id: str
    outcome: Literal['failed', 'uncertain']
    diagnostic: str

# Key is (incarnation, reply_id). Fixture reply_id is 'reply:N' (canonical
# positive decimal, no leading zero), for the Nth locally accepted outbox reply
# in that incarnation. Bind this slot once to the actual nonempty acceptance
# receipt ID. Use the actual transported ID to look up that binding, NOT send
# order: an unrelated/reordered dispatch cannot take the next response. Refuse
# missing or duplicate bindings/responses. No slot on rejection, no remote
# outcome without dispatch. This lookup does not rewrite production IDs or v1
# evidence. Continuing pre-tool text is an update, not a local acceptance;
# allocate no slot or response for it. These rows drive the offline transport,
# not local acceptance.
TransportResponse: TypeAlias = DeliverySuccess | DeliveryFailure

class _GateStep(TypedDict):
    incarnation: int
    boundary: GateName
    occurrence: int  # Nth actual reach of this Gate in this incarnation, across turns
    stimulus: ReplayName

class Rendezvous(_GateStep):
    fault: None

class FaultStep(_GateStep):
    fault: FaultName
    # At the named Gate arm one injection at the named actual endpoint stage;
    # visit 1 is the first such stage at/after the trigger, not the next turn.
    site: Literal['authority_check', 'tool_after_issue', 'outbox_before_accept',
                  'remote_delivery', 'memory_close', 'close_checkpoint', 'close_receipt']
    visit: int

# Schedule order breaks ties at the same trigger. Each matching row fires once;
# repeated stimuli are distinct rows (e.g. repeated stop at one held Gate).
# stimulus must equal the selected Replay: perform its scripted control action
# at this Gate, not when a timer expires. A plain rendezvous injects no fault.
# FaultStep arms the named failure at the specified stage of this incarnation;
# e.g. revoked at authority_check changes publication before the real check,
# transport at tool_after_issue loses confirmation, outbox_rejected precedes
# acceptance, and remote_delivery cannot change an accepted local receipt.
# Incompatible site/kind/script, missing required reach, or untaken armed fault
# on the selected terminal path is a fixture/run error, not a passing trace.
# Never copy a scheduled fault into a result or infer extent/closure from it:
# observe the real checks, receipts, save and transport outcomes independently.
# Shared lease-race programs (both wires, incarnation 1). The native driver
# and the reference child perform the following actions in order; the edge
# only holds the declared rendezvous. Indices below are zero-based ingress
# indices. Post each envelope once, never pre-post the entire stream. Await
# each named post's reduction/observation before the next dependent action:
# enqueue success alone is not reduction. Wait off the owner loop. A missing
# hold, unexpected owner, rejected post or missing observation fails the run;
# release holds and join on failure. No sleep or fabricated success receipt.
#
# priority_and_barriers:
# 1. From idle, enable 'quiescing:reset', then 'quiescing:shutdown'. Post
#    ingress[0]; observe it pending, no lease. Probe background admission on
#    that view (barrier). Clear only 'quiescing:reset'; probe again with
#    'quiescing:shutdown' alone (still barrier). Clear 'quiescing:shutdown';
#    let the queued chat take its reservation. These holds invoke no service.
# 2. The sole schedule row holds first_tool_in_flight occurrence 1, fault=None.
#    While that call is held post ingress[1], observe it queued for this chat,
#    then release the gate. It is acknowledged at the post-batch safe point,
#    not admitted as a second lease. The opening reply binding is unchanged.
# 3. Only after genuine task release, post any remaining ingress in order,
#    one new opening per release. A package with a second terminal reply must
#    supply its own later opening, never count the interjection as that turn.
#
# stale_teardown:
# 1. Post only ingress[0]. Let it finish normally, including its matching
#    task-finished reduction. Retain the released lease (ID, kind, generation)
#    from this observation; never withhold the real join or an effect result.
# 2. Post ingress[1], the sole successor. The sole schedule row holds
#    model_stream_open for the successor's first send, fault=None. Its global
#    occurrence is one plus the first turn's model-send count. While held,
#    present exactly one duplicate TaskFinished for the retained first lease
#    to the real scheduler. Wait for stale(task_finished) naming that old lease
#    and the running successor. Check ownership while held, then release the
#    gate. Finish the successor normally, with no further posts. Check its L1
#    through the joined history evidence, not a second live history reader.
#
# The rows select those actual holds; they are not extra barrier/teardown posts
# or evidence. Both packages must correlate all request groups, ordered call
# IDs and terminal reply slots with the turns these programs actually admit.
ScheduleRecord: TypeAlias = Rendezvous | FaultStep

class FixtureView:
    """Each records() opens an independent streaming cursor in package order.
    Records are consumer-owned; mutation cannot affect this or another cursor.
    Long history uses the same six streams. Exhaustion means verified stream end.
    """
    @overload
    def records(self, stream: Literal['ingress']) -> Iterator[IngressRecord]: ...
    @overload
    def records(self, stream: Literal['tool_schemas']) -> Iterator[ToolSchemaRecord]: ...
    @overload
    def records(self, stream: Literal['provider_frames']) -> Iterator[ProviderFrame]: ...
    @overload
    def records(self, stream: Literal['tool_responses']) -> Iterator[ToolResponse]: ...
    @overload
    def records(self, stream: Literal['transport_responses']) -> Iterator[TransportResponse]: ...
    @overload
    def records(self, stream: Literal['schedule']) -> Iterator[ScheduleRecord]: ...
    def close(self) -> None:
        """Release this run's readers, invalidating its cursors; idempotent."""
        ...

def open_fixture(file: Path, script: ReplayName, wire: WireName, sha256: str) -> FixtureView: ...
