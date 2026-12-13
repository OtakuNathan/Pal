---- MODULE CompactFixedSuccessorSafety ----
EXTENDS CompactAdmissionPhase, Naturals
\* The native detached-successor composition of the generated compact
\* program. The identity "fixed" covers the fixed preamble and optional
\* retained ordinary R together. The legacy separate pending-count path
\* is excluded. Output validation, count budget and physical join are
\* covered by the existing evidence/physical models.
VARIABLES fixed, started, claimed, built, joined, counted, published
vars == <<state,event,fixed,started,claimed,built,joined,counted,published>>
SafetyInit ==
  /\ Init /\ fixed \in 1..2 /\ started=FALSE
  /\ claimed=0 /\ built=0 /\ joined=FALSE /\ counted=0 /\ published=0
Start ==
  /\ state="Source" /\ ~started
  /\ \E offered \in 1..2:
       /\ offered=fixed /\ claimed'=offered
  /\ started'=TRUE
  /\ UNCHANGED <<state,event,fixed,built,joined,counted,published>>
Advance ==
  /\ started /\ Next
  /\ event' \in {"AllowDescribe","Authorize","Submitted","Reject"}
  /\ UNCHANGED <<fixed,started,claimed,built,joined,counted,published>>
Build ==
  /\ state="Successor" /\ built=0
  /\ \E preamble \in 1..2:
       /\ preamble=fixed /\ built'=preamble
  /\ UNCHANGED <<state,event,fixed,started,claimed,joined,counted,published>>
JoinCount ==
  /\ state="Successor" /\ built#0 /\ ~joined
  /\ \E receipt \in 1..2:
       /\ receipt=built /\ counted'=receipt
  /\ joined'=TRUE
  /\ UNCHANGED <<state,event,fixed,started,claimed,built,published>>
Check ==
  /\ joined /\ counted#0
  /\ Next /\ event'="CheckSuccessor"
  /\ UNCHANGED <<fixed,started,claimed,built,joined,counted,published>>
Accept ==
  /\ Next /\ event'="Accept" /\ published'=counted
  /\ UNCHANGED <<fixed,started,claimed,built,joined,counted>>
SafetySpec == SafetyInit /\ [][Start \/ Advance \/ Build \/ JoinCount \/ Check \/ Accept]_vars
ExactStart == started => claimed=fixed
ExactSuccessor == built#0 => built=fixed
ExactCount == joined => counted=built /\ counted=fixed
PublicationAfterCount == state="Complete" => joined /\ published=fixed
====
