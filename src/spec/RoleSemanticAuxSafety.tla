---- MODULE RoleSemanticAuxSafety ----
EXTENDS RoleSemanticAuxPhase, Naturals
\* One auxiliary operation, optionally preceded by provider admission.
VARIABLES count, observed, joined
vars == <<state,event,count,observed,joined>>
SafetyInit == Init /\ count=0 /\ observed="none" /\ joined=FALSE
Accept ==
  /\ state="Before" /\ Next /\ event'="Accept"
  /\ UNCHANGED <<count,observed,joined>>
Receive ==
  /\ state \in {"Before","Accepted"} /\ Next /\ event'="Receive"
  /\ observed' \in {"expected","wrong"} /\ observed'="expected"
  /\ count'=count+1 /\ UNCHANGED joined
Join ==
  /\ state="Receipt" /\ Next /\ event'="Join"
  /\ joined'=TRUE /\ UNCHANGED <<count,observed>>
Refuse == UNCHANGED vars
SafetyNext == Accept \/ Receive \/ Join \/ Refuse
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
OneReceipt == count \in 0..1
ExpectedReceipt == count>0 => observed="expected"
JoinRequiresReceipt == joined => (count=1 /\ state="Joined")
====
