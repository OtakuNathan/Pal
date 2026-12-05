---- MODULE ModelRecoveryBudgetSafety ----
EXTENDS ModelRecoveryBudgetPhase, Naturals
VARIABLES needCount, required, fits, reported, physical, cancelled, admitted,
          probe, consumed, consumedTicket
vars == <<state,event,needCount,required,fits,reported,physical,cancelled,admitted,
          probe,consumed,consumedTicket>>
SafetyInit == Init /\ needCount \in BOOLEAN /\ required \in BOOLEAN
              /\ (required => needCount) /\ fits \in BOOLEAN
              /\ reported=FALSE /\ physical=~needCount /\ cancelled=FALSE
              /\ admitted=FALSE /\ probe=5 /\ consumed=FALSE /\ consumedTicket=0
Local == /\ ~needCount /\ Next /\ (IF fits THEN event'="LocalAllowed" ELSE event'="LocalRefused")
         /\ admitted'=fits
         /\ UNCHANGED <<needCount,required,fits,reported,physical,cancelled,probe,consumed,consumedTicket>>
OpenCount == /\ needCount /\ Next /\ event'="NeedCount"
             /\ UNCHANGED <<needCount,required,fits,reported,physical,cancelled,admitted,probe,consumed,consumedTicket>>
Report == /\ state="Counting" /\ ~reported /\ ~physical /\ reported'=TRUE
          /\ UNCHANGED <<state,event,needCount,required,fits,physical,cancelled,admitted,probe,consumed,consumedTicket>>
PhysicalClose == /\ state="Counting" /\ ~physical /\ physical'=TRUE
                 /\ UNCHANGED <<state,event,needCount,required,fits,reported,cancelled,admitted,probe,consumed,consumedTicket>>
Join == /\ physical /\ Next /\ event'="CountJoined"
        /\ UNCHANGED <<needCount,required,fits,reported,physical,cancelled,admitted,probe,consumed,consumedTicket>>
Cancel == /\ state \in {"Counting","Joined"} /\ ~cancelled /\ cancelled'=TRUE
          /\ UNCHANGED <<state,event,needCount,required,fits,reported,physical,admitted,probe,consumed,consumedTicket>>
Settle == /\ Next
          /\ LET allow == fits /\ ~cancelled /\ (~required \/ reported)
              IN /\ (IF allow THEN event'="CountAllowed" ELSE event'="CountRefused")
                 /\ admitted'=allow
          /\ UNCHANGED <<needCount,required,fits,reported,physical,cancelled,probe,consumed,consumedTicket>>
Consume == /\ Next /\ event'="Consume" /\ admitted /\ ~consumed /\ physical
           /\ \E ticket \in 0..(probe+2):
                /\ ticket=probe+1 /\ consumedTicket'=ticket
           /\ consumed'=TRUE
           /\ UNCHANGED <<needCount,required,fits,reported,physical,cancelled,admitted,probe>>
SafetyNext == Local \/ OpenCount \/ Report \/ PhysicalClose \/ Join \/ Cancel \/ Settle \/ Consume
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
PhysicalBeforeAdmission == state \in {"Joined","Ready","Consumed"} => physical
RequiredCountExact == admitted /\ required => reported
CancellationFence == cancelled => ~admitted
OnlyFits == admitted => fits
ExactCandidate == consumed => admitted /\ consumedTicket=probe+1
ConsumedExact == consumed = (state="Consumed")
====
