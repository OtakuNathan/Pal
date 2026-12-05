---- MODULE AnthropicBlockSafety ----
EXTENDS AnthropicBlockPhase, Naturals
CONSTANT Limit
VARIABLES committed,openIndex,kind,signature,finished,attempted,attemptKind,last
vars == <<state,event,committed,openIndex,kind,signature,finished,attempted,attemptKind,last>>
Kinds == {"text","thinking","tool","redacted"}
SafetyInit ==
  /\ Init /\ committed=0 /\ openIndex=0 /\ kind="none"
  /\ signature=FALSE /\ finished=FALSE /\ attempted=0 /\ attemptKind="none" /\ last="init"
Start ==
  /\ Next /\ event'="Start" /\ last'="start"
  /\ UNCHANGED <<committed,openIndex,kind,signature,finished,attempted,attemptKind>>
Open ==
  /\ state="BetweenBlocks" /\ committed<Limit /\ ~finished
  /\ \E i \in 1..Limit:
      /\ i=committed+1 /\ attempted'=i /\ openIndex'=i
  /\ kind' \in Kinds /\ signature' \in BOOLEAN
  /\ Next /\ event'="Open" /\ last'="open"
  /\ UNCHANGED <<committed,finished,attemptKind>>
Delta ==
  /\ state="BlockOpen"
  /\ \E i \in 1..Limit:
      /\ i=openIndex /\ attempted'=i
  /\ \E k \in Kinds:
      /\ k=kind /\ attemptKind'=k
  /\ Next /\ event'="Delta" /\ last'="delta"
  /\ signature' \in BOOLEAN /\ (signature => signature')
  /\ UNCHANGED <<committed,openIndex,kind,finished>>
Close ==
  /\ state="BlockOpen" /\ (kind#"thinking" \/ signature)
  /\ \E i \in 1..Limit:
      /\ i=openIndex /\ attempted'=i
  /\ Next /\ event'="Close" /\ last'="close"
  /\ committed'=committed+1 /\ openIndex'=0
  /\ UNCHANGED <<kind,signature,finished,attemptKind>>
Abandon ==
  /\ state="BlockOpen" /\ kind="tool"
  /\ Next /\ event'="Abandon" /\ last'="abandon"
  /\ attempted'=openIndex /\ openIndex'=0 /\ committed'=committed
  /\ finished'=TRUE
  /\ UNCHANGED <<kind,signature,attemptKind>>
Metadata ==
  /\ Next /\ event'="Metadata" /\ last'="metadata"
  /\ finished' \in BOOLEAN /\ (finished => finished')
  /\ UNCHANGED <<committed,openIndex,kind,signature,attempted,attemptKind>>
Stop ==
  /\ Next /\ event'="Stop" /\ last'="stop"
  /\ UNCHANGED <<committed,openIndex,kind,signature,finished,attempted,attemptKind>>
SafetyNext == Start \/ Open \/ Delta \/ Close \/ Abandon \/ Metadata \/ Stop
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
OpenExact == (openIndex#0) = (state="BlockOpen") /\ (openIndex#0 => openIndex=committed+1)
OpenBeforeFinish == state="BlockOpen" => ~finished
DeltaExact == last="delta" => attempted=openIndex /\ attemptKind=kind
CommitExact == last="close" => attempted=committed /\ (kind#"thinking" \/ signature)
AbandonExact == last="abandon" => kind="tool" /\ attempted=committed+1 /\ openIndex=0 /\ finished
====
