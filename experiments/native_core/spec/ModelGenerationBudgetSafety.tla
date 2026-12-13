---- MODULE ModelGenerationBudgetSafety ----
EXTENDS ModelGenerationBudgetPhase, Naturals
VARIABLES seed, countedSeed, carrier, observed, joinReceipt, usedSeed, sent, retired
vars == <<state,event,seed,countedSeed,carrier,observed,joinReceipt,usedSeed,sent,retired>>
Verdicts == {"Fits","OverBudget","Refuse"}

SafetyInit ==
  /\ Init /\ seed=0 /\ countedSeed=0 /\ carrier="none"
  /\ observed="none" /\ joinReceipt=0 /\ usedSeed=0
  /\ sent=FALSE /\ retired=FALSE

Prepare == /\ ~retired /\ Next /\ event' \in Verdicts \cup {"Probe"}
           /\ state="Unprepared" /\ seed' \in 1..2
           /\ UNCHANGED <<countedSeed,carrier,observed,joinReceipt,usedSeed,sent,retired>>

ClaimCount == /\ ~retired /\ Next /\ event'="StartCount"
              /\ countedSeed' \in 1..2 /\ countedSeed'=seed
              /\ carrier'="opening"
              /\ UNCHANGED <<seed,observed,joinReceipt,usedSeed,sent,retired>>

Opened == /\ state="Counting" /\ carrier="opening"
          /\ carrier'="live"
          /\ UNCHANGED <<state,event,seed,countedSeed,observed,joinReceipt,usedSeed,sent,retired>>

OpeningVerdict == /\ carrier="opening" /\ Next /\ event' \in Verdicts
                  /\ carrier'="none"
                  /\ UNCHANGED <<seed,countedSeed,observed,joinReceipt,usedSeed,sent,retired>>

Observe == /\ carrier="live" /\ observed="none" /\ observed' \in Verdicts
           /\ UNCHANGED <<state,event,seed,countedSeed,carrier,joinReceipt,usedSeed,sent,retired>>

Join == /\ carrier="live" /\ Next
        /\ joinReceipt' \in 1..2 /\ joinReceipt'=1
        /\ event'=IF observed="none" THEN "Refuse" ELSE observed
        /\ carrier'="none"
        /\ UNCHANGED <<seed,countedSeed,observed,usedSeed,sent,retired>>

Submit == /\ ~retired /\ ~sent /\ state="Ready"
          /\ usedSeed' \in 1..2 /\ usedSeed'=seed
          /\ sent'=TRUE
          /\ UNCHANGED <<state,event,seed,countedSeed,carrier,observed,joinReceipt,retired>>

Retire == /\ ~retired /\ state # "Counting" /\ retired'=TRUE
          /\ UNCHANGED <<state,event,seed,countedSeed,carrier,observed,joinReceipt,usedSeed,sent>>

SafetyNext == Prepare \/ ClaimCount \/ Opened \/ OpeningVerdict \/ Observe \/ Join \/ Submit \/ Retire
SafetySpec == SafetyInit /\ [][SafetyNext]_vars

AdmittedOnly == sent => state="Ready"
ExactSeed == (countedSeed # 0 => countedSeed=seed) /\ (sent => usedSeed=seed)
PhysicalJoin == (sent => carrier="none") /\ (joinReceipt # 0 => joinReceipt=1)
NoRetiredCount == retired => carrier="none"
CountVerdict == (joinReceipt # 0 /\ state="Ready") => observed="Fits"
====
