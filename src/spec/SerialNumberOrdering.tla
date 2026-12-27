---- MODULE SerialNumberOrdering ----
EXTENDS SerialNumber

\* One identity per successful CAS, except for the reserved exhaustion
\* sentinel. A losing producer observes the winner and cannot roll it back.
Rank(s) == 2 * s.payload + (IF s.mode = "Odd" THEN 1 ELSE 0)
Last == 2 * MaxPayload + 1
OrderedStep ==
  /\ Rank(state') = Rank(state) + 1
  /\ Rank(state') <= Last
  /\ Rank(state) < Last
Ordered == [][OrderedStep]_state
====
