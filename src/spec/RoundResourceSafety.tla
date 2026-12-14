---- MODULE RoundResourceSafety ----
EXTENDS RoundResourcePhase, Naturals

VARIABLES requireJoin, submitted, joined, starts, completions, accepts, closes, appliedCancel

RVars == <<state,event,requireJoin,submitted,joined,starts,completions,accepts,closes,appliedCancel>>
RInit == /\ Init /\ requireJoin \in BOOLEAN /\ submitted = FALSE /\ joined = FALSE
         /\ starts = 0 /\ completions = 0 /\ accepts = 0 /\ closes = 0 /\ appliedCancel = FALSE

Move == /\ Next
        /\ (event' = "Complete" /\ requireJoin => joined)
        /\ starts' = starts + IF event' = "Begin" THEN 1 ELSE 0
        /\ completions' = completions + IF event' = "Complete" THEN 1 ELSE 0
        /\ accepts' = accepts + IF event' = "Accept" THEN 1 ELSE 0
        /\ closes' = closes + IF event' = "Close" THEN 1 ELSE 0
        /\ appliedCancel' = IF event' = "Close" THEN (state = "Generating" /\ submitted /\ joined) ELSE appliedCancel
        /\ UNCHANGED <<requireJoin,submitted,joined>>

Submission == /\ state = "Generating" /\ ~joined
              /\ submitted' = TRUE
              /\ UNCHANGED <<state,event,requireJoin,joined,starts,completions,accepts,closes,appliedCancel>>

Join == /\ state = "Generating" /\ ~joined
        /\ joined' = TRUE
        /\ UNCHANGED <<state,event,requireJoin,submitted,starts,completions,accepts,closes,appliedCancel>>

RNext == Move \/ Submission \/ Join
RSpec == RInit /\ [][RNext]_RVars
ExactlyOnce == accepts <= completions /\ completions <= starts /\ starts <= 1 /\ closes <= 1
JoinBeforeCompletion == ~requireJoin \/ completions = 0 \/ joined
EvidenceAfterStart == ~(submitted \/ joined) \/ starts = 1
CloseAuthority == (state = "Closed") <=> (closes = 1)
CancelEvidence == ~appliedCancel \/ (state = "Closed" /\ submitted /\ joined /\ completions = 0)
====
