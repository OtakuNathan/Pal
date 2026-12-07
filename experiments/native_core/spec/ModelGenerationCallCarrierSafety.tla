---- MODULE ModelGenerationCallCarrierSafety ----
EXTENDS ModelGenerationCallPhase, Naturals
VARIABLES root, joined, receipt, recovery, recoveryStarted
vars == <<state,event,root,joined,receipt,recovery,recoveryStarted>>
Invoking == {"Invoking","ResumedInvoking"}

SafetyInit ==
  /\ Init /\ root="none" /\ joined=FALSE /\ receipt=0
  /\ recovery=FALSE /\ recoveryStarted=FALSE

Cold == /\ Next /\ event' \in {"Refresh","Reopen"}
        /\ UNCHANGED <<root,joined,receipt,recovery,recoveryStarted>>

Claim == /\ Next /\ event'="Start" /\ root'="opening"
         /\ UNCHANGED <<joined,receipt,recovery,recoveryStarted>>

Opening == /\ state \in Invoking /\ root="opening"
           /\ root' \in {"none","carrier"}
           /\ UNCHANGED <<state,event,joined,receipt,recovery,recoveryStarted>>

Join == /\ state \in Invoking /\ root="carrier"
        /\ receipt' \in 1..2 /\ receipt'=1
        /\ root'="none" /\ joined'=TRUE
        /\ UNCHANGED <<state,event,recovery,recoveryStarted>>

StartRecovery == /\ state \in Invoking /\ joined /\ ~recoveryStarted
                 /\ recovery'=TRUE /\ recoveryStarted'=TRUE
                 /\ UNCHANGED <<state,event,root,joined,receipt>>

ReleaseRecovery == /\ recovery /\ recovery'=FALSE
                   /\ UNCHANGED <<state,event,root,joined,receipt,recoveryStarted>>

Close == /\ Next /\ event' \in {"Finish","Retire"}
         /\ root="none" /\ ~recovery
         /\ UNCHANGED <<root,joined,receipt,recovery,recoveryStarted>>

SafetyNext == Cold \/ Claim \/ Opening \/ Join \/ StartRecovery \/ ReleaseRecovery \/ Close
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
NoClosedOutstanding == state="Closed" => root="none" /\ ~recovery
ExactJoin == joined => receipt=1 /\ root="none"
RecoveryAfterJoin == recoveryStarted => joined
====
