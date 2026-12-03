---- MODULE ModelHostAdmissionSafety ----
EXTENDS ModelHostStreamPhase, Naturals
VARIABLES requested, current, selected, wire
vars == <<state,event,requested,current,selected,wire>>
\* Pins 1 and 3 carry identical immutable configuration, pin 2 differs.
Pins == 1..3
Config == [p \in 0..3 |-> IF p=3 THEN 1 ELSE p]
SameConfig == current#0 /\ (current=requested \/ Config[current]=Config[requested])
SafetyInit ==
  /\ Init /\ requested \in Pins /\ current \in 0..3
  /\ selected=0 /\ wire=0
\* Mount and select are a single FF owner action. A subsequent replacement
\* changes the live index, never the stream's owning generation.
Select ==
  /\ state="Prepared" /\ selected=0
  /\ current'=IF SameConfig THEN current ELSE requested
  /\ selected'=Config[current']
  /\ UNCHANGED <<state,event,requested,wire>>
Reload ==
  /\ current' \in 0..3
  /\ UNCHANGED <<state,event,requested,selected,wire>>
Publish ==
  /\ state="Prepared" /\ selected#0
  /\ Next /\ event'="Publish"
  /\ UNCHANGED <<requested,current,selected,wire>>
Refuse ==
  /\ state="Prepared" /\ Next /\ event'="Refuse"
  /\ UNCHANGED <<requested,current,selected,wire>>
Pull ==
  /\ state="Open" /\ Next /\ event'="BeginPull" /\ wire'=selected
  /\ UNCHANGED <<requested,current,selected>>
PullJoined ==
  /\ state="Pulling" /\ Next /\ event'="PullJoined"
  /\ UNCHANGED <<requested,current,selected,wire>>
BeginClose ==
  /\ state="Open" /\ Next /\ event'="BeginClose"
  /\ UNCHANGED <<requested,current,selected,wire>>
Join ==
  /\ state="Closing" /\ Next /\ event'="Join"
  /\ UNCHANGED <<requested,current,selected,wire>>
SafetyNext == Select \/ Reload \/ Publish \/ Refuse \/ Pull \/ PullJoined \/ BeginClose \/ Join
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactSelect == (state \in {"Open","Pulling","Closing"} \/ selected#0) => selected=Config[requested]
ExactWire == (state="Pulling" \/ wire#0) => wire=Config[requested]
====
