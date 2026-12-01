---- MODULE InteractionStepSafety ----
EXTENDS InteractionStepPhase, Naturals
CONSTANT Limit
VARIABLES committed,active,kind,signature,initialSignature,asked,askedKind,consistent,last
vars == <<state,event,committed,active,kind,signature,initialSignature,asked,askedKind,consistent,last>>
Kinds == {"text","thought","call"}
Signatures == {0,1,2}
SafetyInit ==
  /\ Init /\ committed=0 /\ active=0 /\ kind="none"
  /\ signature=0 /\ initialSignature=0 /\ asked=0 /\ askedKind="none"
  /\ consistent=TRUE /\ last="init"
Start ==
  /\ Next /\ event' \in {"Start","Progress"} /\ last'="start"
  /\ UNCHANGED <<committed,active,kind,signature,initialSignature,asked,askedKind,consistent>>
Open ==
  /\ Next /\ event'="Open" /\ committed<Limit
  /\ \E i \in 1..Limit:
      /\ i=committed+1 /\ asked'=i /\ active'=i
  /\ kind' \in Kinds /\ signature' \in Signatures /\ initialSignature'=signature'
  /\ last'="open"
  /\ UNCHANGED <<committed,askedKind,consistent>>
Delta ==
  /\ Next /\ event'="Delta"
  /\ \E i \in 1..Limit:
      /\ i=active /\ asked'=i
  /\ \E k \in Kinds:
      /\ k=kind /\ askedKind'=k
  /\ signature'=signature /\ last'="delta"
  /\ UNCHANGED <<committed,active,kind,initialSignature,consistent>>
Sign ==
  /\ Next /\ event'="Delta" /\ kind="thought"
  /\ \E s \in 1..2:
      /\ signature \in {0,s}
      /\ signature'=s
  /\ initialSignature'=IF initialSignature=0 THEN signature' ELSE initialSignature
  /\ last'="sign" /\ asked'=active /\ askedKind'=kind
  /\ UNCHANGED <<committed,active,kind,consistent>>
Close ==
  /\ Next /\ event'="Close"
  /\ \E i \in 1..Limit:
      /\ i=active /\ asked'=i
  /\ active'=0 /\ committed'=committed+1
  /\ consistent'=TRUE /\ last'="close"
  /\ UNCHANGED <<kind,signature,initialSignature,askedKind>>
Settle ==
  /\ Next /\ event'="Settle" /\ consistent'=TRUE /\ last'="settle"
  /\ UNCHANGED <<committed,active,kind,signature,initialSignature,asked,askedKind>>
SafetyNext == Start \/ Open \/ Delta \/ Sign \/ Close \/ Settle
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ActiveExact == (active#0)=(state="StepOpen") /\ (active#0 => active=committed+1)
DeltaExact == last \in {"delta","sign"} => asked=active /\ askedKind=kind
SignatureStable == initialSignature#0 => signature=initialSignature
CloseExact == last="close" => asked=committed /\ consistent
SettledExact == state="Settled" => active=0 /\ consistent
====
