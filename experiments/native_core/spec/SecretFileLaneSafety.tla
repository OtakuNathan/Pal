---- MODULE SecretFileLaneSafety ----
EXTENDS SecretFileLanePhase, Naturals
VARIABLES pending, physical, held, command, exact
vars == <<state,event,pending,physical,held,command,exact>>
Ids == 1..2
SafetyInit == Init /\ pending=FALSE /\ physical=FALSE /\ held=0 /\ command=0 /\ exact=TRUE
Acquire == /\ Next /\ event'="Acquire"
           /\ command' \in Ids /\ pending'=TRUE /\ physical'=FALSE
           /\ UNCHANGED <<held,exact>>
Physical == /\ pending /\ ~physical /\ physical'=TRUE
            /\ UNCHANGED <<state,event,pending,held,command,exact>>
Opened == /\ physical /\ Next /\ event'="Opened"
          /\ held'=command /\ pending'=FALSE /\ physical'=FALSE
          /\ exact'=(exact /\ physical)
          /\ UNCHANGED command
ReadFailed == /\ physical /\ Next /\ event'="ReadFailed"
              /\ held'=0 /\ pending'=FALSE /\ physical'=FALSE
              /\ exact'=(exact /\ physical)
              /\ UNCHANGED command
ReadBusy == /\ physical /\ Next /\ event'="ReadBusy"
            /\ pending'=TRUE /\ physical'=FALSE
            /\ exact'=(exact /\ physical)
            /\ UNCHANGED <<held,command>>
Retry == /\ physical /\ Next /\ event'="Retry"
         /\ pending'=TRUE /\ physical'=FALSE
         /\ exact'=(exact /\ physical)
         /\ UNCHANGED <<held,command>>
WaitFailed == /\ physical /\ Next /\ event'="WaitFailed"
              /\ pending'=FALSE /\ physical'=FALSE
              /\ exact'=(exact /\ physical)
              /\ UNCHANGED <<held,command>>
Abandon == /\ Next /\ event'="Abandon"
           /\ \E request \in Ids:
                /\ request=held
                /\ exact'=(exact /\ request=held)
           /\ held'=0 /\ UNCHANGED <<pending,physical,command>>
Finish == /\ Next /\ event'="Finish"
          /\ \E request \in Ids:
               /\ request=held
               /\ command'=request
          /\ pending'=TRUE /\ physical'=FALSE
          /\ UNCHANGED <<held,exact>>
Finished == /\ physical /\ Next /\ event'="Finished"
            /\ held'=0 /\ pending'=FALSE /\ physical'=FALSE
            /\ exact'=(exact /\ physical /\ command=held)
            /\ UNCHANGED command
Close == /\ Next /\ event'="Close" /\ UNCHANGED <<pending,physical,held,command,exact>>
SafetyNext == Acquire \/ Physical \/ Opened \/ ReadFailed \/ ReadBusy \/ Retry \/ WaitFailed \/ Abandon \/ Finish \/ Finished \/ Close
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
PendingExact == pending = (state \in {"Reading","Waiting","Finishing"})
HeldExact == (held#0) = (state \in {"Held","Finishing"})
CommandExact == state="Finishing" => command=held
PhysicalJoined == exact
====
