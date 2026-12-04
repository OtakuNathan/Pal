---- MODULE ModelSocketOwnerSafety ----
EXTENDS Naturals, FiniteSets
CONSTANTS Limit, Capacity
VARIABLES open, nextId, active, issued, pending, detached, safeSubmit
vars == <<open,nextId,active,issued,pending,detached,safeSubmit>>
Ids == 1..Limit
Init ==
  /\ open = TRUE /\ nextId = 1
  /\ active = {} /\ issued = {} /\ pending = {} /\ detached = {}
  /\ safeSubmit = TRUE
Stage ==
  /\ open /\ nextId \in Ids /\ Cardinality(active) < Capacity
  /\ active' = active \cup {nextId}
  /\ issued' = issued \cup {nextId}
  /\ nextId' = nextId + 1
  /\ UNCHANGED <<open,pending,detached,safeSubmit>>
Submit(i) ==
  /\ i \in active /\ i \notin pending
  /\ pending' = pending \cup {i}
  /\ safeSubmit' = (safeSubmit /\ open /\ i \in active)
  /\ UNCHANGED <<open,nextId,active,issued,detached>>
Drop(i) ==
  /\ i \in active
  /\ active' = active \ {i}
  /\ detached' = detached \cup ({i} \cap pending)
  /\ UNCHANGED <<open,nextId,issued,pending,safeSubmit>>
Shutdown ==
  /\ open
  /\ open' = FALSE /\ active' = {}
  /\ detached' = detached \cup (active \cap pending)
  /\ UNCHANGED <<nextId,issued,pending,safeSubmit>>
Join(i) ==
  /\ i \in pending /\ i \in (active \cup detached)
  /\ pending' = pending \ {i} /\ detached' = detached \ {i}
  /\ UNCHANGED <<open,nextId,active,issued,safeSubmit>>
Next == Stage \/ Shutdown \/ \E i \in Ids: Submit(i) \/ Drop(i) \/ Join(i)
Spec == Init /\ [][Next]_vars
UniqueCapacity == Cardinality(active) <= Capacity /\ active \subseteq issued
FreshIdentity == nextId \notin issued /\ issued \subseteq 1..(nextId-1)
PendingOwned == pending \subseteq (active \cup detached) /\ detached \subseteq pending /\ active \cap detached = {}
ClosedEmpty == ~open => active = {}
SafeSubmission == safeSubmit
====
