---- MODULE ModelHostAdmissionSafety ----
EXTENDS ModelHostStreamPhase, Naturals
VARIABLES requested, current, selected, wire
vars == <<state,event,requested,current,selected,wire>>
SafetyInit ==
  /\ Init /\ requested \in 1..2 /\ current \in 1..2
  /\ selected=0 /\ wire=0
\* Mount and select are a single FF owner action. A subsequent replacement
\* changes the live index, never the stream's owning generation.
Select ==
  /\ state="Prepared" /\ selected=0
  /\ current'=requested /\ selected'=requested
  /\ UNCHANGED <<state,event,requested,wire>>
Reload ==
  /\ current' \in 1..2
  /\ UNCHANGED <<state,event,requested,selected,wire>>
Publish ==
  /\ state="Prepared" /\ selected#0
  /\ Next /\ event'="Publish"
  /\ UNCHANGED <<requested,current,selected,wire>>
Refuse ==
  /\ state="Prepared" /\ Next /\ event'="Refuse"
  /\ UNCHANGED <<requested,current,selected,wire>>
Pull ==
  /\ state="Open" /\ wire'=selected
  /\ UNCHANGED <<state,event,requested,current,selected>>
BeginClose ==
  /\ state="Open" /\ Next /\ event'="BeginClose"
  /\ UNCHANGED <<requested,current,selected,wire>>
Join ==
  /\ state="Closing" /\ Next /\ event'="Join"
  /\ UNCHANGED <<requested,current,selected,wire>>
SafetyNext == Select \/ Reload \/ Publish \/ Refuse \/ Pull \/ BeginClose \/ Join
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactSelect == selected=0 \/ selected=requested
ExactWire == wire=0 \/ wire=requested
====
