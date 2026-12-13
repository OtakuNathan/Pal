---- MODULE QueuedHumanRouteCustody ----
EXTENDS Naturals, Sequences

\* Payload/authority abstraction of one repeated provider correlation id.
\* The existing generated LocalResidentTextPhase owns lifecycle topology.
\* An old queued physical value may outlive its original reply route.
VARIABLES active, issued, queued, priorActive, priorIssued, claim, last
vars == <<active, issued, queued, priorActive, priorIssued, claim, last>>
CustodyInit ==
  /\ active=0 /\ issued=0 /\ queued = << >>
  /\ priorActive=0 /\ priorIssued=0 /\ claim=0 /\ last="init"
Offer ==
  /\ active=0 /\ issued<2
  /\ issued'=issued+1 /\ active'=issued'
  /\ last'="offer"
  /\ UNCHANGED <<queued,claim>>
Snapshot ==
  /\ claim' \in 1..2 /\ claim'=active
  /\ last'="snapshot"
  /\ UNCHANGED <<active,issued,queued>>
Submit ==
  /\ Len(queued)<2
  /\ claim' \in 1..2 /\ claim'=active
  /\ \E terminal \in BOOLEAN:
       queued'=Append(queued,[token |-> claim', terminal |-> terminal])
  /\ last'="submit"
  /\ UNCHANGED <<active,issued>>
Render ==
  /\ Len(queued)>0
  /\ claim'=Head(queued).token /\ claim'=active
  /\ queued'=Tail(queued)
  /\ active'=IF Head(queued).terminal THEN 0 ELSE active
  /\ last'="render"
  /\ UNCHANGED issued
RefuseStale ==
  /\ Len(queued)>0
  /\ claim'=Head(queued).token /\ claim'#active
  /\ queued'=Tail(queued)
  /\ last'="refuse_stale"
  /\ UNCHANGED <<issued,active>>
CustodyNext ==
  /\ (Offer \/ Snapshot \/ Submit \/ Render \/ RefuseStale)
  /\ priorActive'=active /\ priorIssued'=issued
CustodySpec == CustodyInit /\ [][CustodyNext]_vars
Nonreuse == last="offer" => active>priorIssued /\ active=issued
ExactSnapshot == last="snapshot" => claim=priorActive /\ priorActive#0
ExactSubmit == last="submit" => claim=priorActive /\ priorActive#0
ExactRender == last="render" => claim=priorActive /\ priorActive#0
RefusalPreservesSuccessor == last="refuse_stale" => active=priorActive
====
