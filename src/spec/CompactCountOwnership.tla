---- MODULE CompactCountOwnership ----
EXTENDS CompactAdmissionPhase, Naturals

VARIABLES owner, live, active, outstanding, applied, last, duplicate
vars == <<state,event,owner,live,active,outstanding,applied,last,duplicate>>
None == <<0,"NONE",0>>

OwnerInit ==
  /\ Init /\ owner=0 /\ live=FALSE /\ active=None
  /\ outstanding={} /\ applied={} /\ last= <<None,None>>
  /\ duplicate=FALSE

Start ==
  /\ ~live /\ owner < 2 /\ owner'=owner+1 /\ live'=TRUE
  /\ state'="Source" /\ event'="NONE" /\ active'=None
  /\ UNCHANGED <<outstanding,applied,last,duplicate>>

Reserve ==
  /\ live /\ active=None /\ state \in {"Source","Submit","Successor"}
  /\ \E target \in 1..2:
       /\ active'= <<owner,state,target>>
       /\ outstanding'=outstanding \cup {active'}
  /\ UNCHANGED <<state,event,owner,live,applied,last,duplicate>>

PreparePending ==
  /\ live /\ active=None /\ state="Pending"
  /\ Next /\ event' \in {"CountPending","AllowDescribe","Reject"}
  /\ IF event'="CountPending"
       THEN \E target \in 1..2:
              /\ active'= <<owner,state',target>>
              /\ outstanding'=outstanding \cup {active'}
       ELSE UNCHANGED <<active,outstanding>>
  /\ UNCHANGED <<owner,live,applied,last,duplicate>>

Receive ==
  \E receipt \in outstanding:
    /\ outstanding'=outstanding \ {receipt}
    /\ IF live /\ receipt=active
          THEN /\ state=receipt[2]
               /\ Next
               /\ event' \in CASE state="Source" -> {"PreparePending","AllowDescribe","Reject"}
                                 [] state="PendingCount" -> {"AllowDescribe","Reject"}
                                 [] state="Submit" -> {"Submitted"}
                                 [] OTHER -> {"CheckSuccessor","Reject"}
               /\ active'=None
               /\ last'= <<receipt,active>>
               /\ duplicate'=(duplicate \/ receipt \in applied)
               /\ applied'=applied \cup {receipt}
          ELSE UNCHANGED <<active,last,applied,duplicate,state,event>>
    /\ UNCHANGED <<owner,live>>

Control ==
  /\ live /\ active=None /\ state \in {"Describe","Binding"}
  /\ Next /\ event' \in {"Authorize","Accept","Reject"}
  /\ live'=IF event'="Accept" THEN FALSE ELSE live
  /\ UNCHANGED <<owner,active,outstanding,applied,last,duplicate>>

Finish ==
  /\ live /\ live'=FALSE /\ active'=None
  /\ IF state \in AllowedTerminals THEN UNCHANGED <<state,event>>
       ELSE /\ Next /\ event'="Reject"
  /\ UNCHANGED <<owner,outstanding,applied,last,duplicate>>

Replay ==
  /\ \E receipt \in applied: outstanding'=outstanding \cup {receipt}
  /\ UNCHANGED <<state,event,owner,live,active,applied,last,duplicate>>

SpecOwner == OwnerInit /\ [][Start \/ Reserve \/ PreparePending \/ Receive \/ Control \/ Finish \/ Replay]_vars
ActiveExact == active=None \/ (live /\ active[1]=owner /\ active[2]=state /\ active \in outstanding)
AppliedExact == last[1]=last[2]
NoDuplicate == ~duplicate
CompleteRetired == state="Complete" => ~live
SubmissionJoined == state="Successor" /\ live => \E target \in 1..2: <<owner,"Submit",target>> \in applied
====
