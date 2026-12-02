---- MODULE ForegroundHandoff ----
EXTENDS ForegroundPhase, Naturals

VARIABLES grants, starts, returns, joined
HVars == <<state, event, grants, starts, returns, joined>>
HInit == Init /\ grants = 0 /\ starts = 0 /\ returns = 0 /\ joined = FALSE

Move == /\ Next
        /\ grants' = IF event' = "Grant" THEN grants + 1 ELSE grants
        /\ starts' = IF event' = "Take" THEN starts + 1 ELSE starts
        /\ returns' = IF event' = "Return" THEN returns + 1 ELSE returns
        /\ UNCHANGED joined

Join == /\ state = "Returned" /\ ~joined /\ joined' = TRUE
        /\ UNCHANGED <<state, event, grants, starts, returns>>

HNext == Move \/ Join
HSpec == HInit /\ [][HNext]_HVars
SingleOwner == returns <= starts /\ starts <= grants /\ grants <= 1
WithdrawnBeforeGrant == state # "Withdrawn" \/ grants = 0
JoinAfterReturn == ~joined \/ returns = 1
====
