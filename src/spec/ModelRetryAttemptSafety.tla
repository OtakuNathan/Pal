---- MODULE ModelRetryAttemptSafety ----
EXTENDS ModelRetryAttemptPhase, Naturals
VARIABLES lower, physical, delayActive, accepted, semantic, cancelled, index, pin, sends, retries, published, actualPin, issued, submissions
vars == <<state,event,lower,physical,delayActive,accepted,semantic,cancelled,index,pin,sends,retries,published,actualPin,issued,submissions>>
Limit == 3
SafetyInit == Init /\ lower=FALSE /\ physical=TRUE /\ delayActive=FALSE
              /\ accepted=FALSE /\ semantic=FALSE /\ cancelled=FALSE /\ index=0
              /\ pin=1 /\ sends=0 /\ retries=0 /\ published=1 /\ actualPin=pin /\ issued=TRUE /\ submissions=1
Opened == /\ Next /\ event'="Opened"
          /\ ~lower /\ physical /\ issued
          /\ lower'=TRUE /\ physical'=FALSE /\ sends'=sends+1
          /\ UNCHANGED <<delayActive,accepted,semantic,cancelled,index,pin,retries,published,actualPin,issued,submissions>>
Observe == /\ state="Active" /\ accepted' \in BOOLEAN /\ semantic' \in BOOLEAN
           /\ (accepted => accepted') /\ (semantic => semantic')
           /\ UNCHANGED <<state,event,lower,physical,delayActive,cancelled,index,pin,sends,retries,published,actualPin,issued,submissions>>
MayRetry == ~cancelled /\ ~accepted /\ ~semantic /\ index+1<Limit
Reject == /\ MayRetry /\ Next /\ event'="Rejected"
          /\ UNCHANGED <<lower,physical,delayActive,accepted,semantic,cancelled,index,pin,sends,retries,published,actualPin,issued,submissions>>
RejectBeforeOpen == /\ MayRetry /\ Next /\ event'="RejectedBeforeOpen" /\ ~lower /\ issued
                    /\ UNCHANGED <<lower,physical,delayActive,accepted,semantic,cancelled,index,pin,sends,retries,published,actualPin,issued,submissions>>
Finish == /\ Next /\ event' \in {"Completed","Refused"}
          /\ UNCHANGED <<lower,physical,delayActive,accepted,semantic,cancelled,index,pin,sends,retries,published,actualPin,issued,submissions>>
PhysicalLowerClose == /\ state \in {"JoiningRejected","Terminal","Active"} /\ lower /\ ~physical
                      /\ physical'=TRUE
                      /\ UNCHANGED <<state,event,lower,delayActive,accepted,semantic,cancelled,index,pin,sends,retries,published,actualPin,issued,submissions>>
Joined == /\ Next /\ event'="JoinedRejected" /\ lower /\ physical
          /\ lower'=FALSE /\ physical'=TRUE
          /\ UNCHANGED <<delayActive,accepted,semantic,cancelled,index,pin,sends,retries,published,actualPin,issued,submissions>>
JoinFailed == /\ Next /\ event'="JoinFailed"
              /\ UNCHANGED <<lower,physical,delayActive,accepted,semantic,cancelled,index,pin,sends,retries,published,actualPin,issued,submissions>>
BeginDelay == /\ Next /\ event'="BeginDelay" /\ ~cancelled /\ physical /\ ~lower
              /\ delayActive'=TRUE
              /\ UNCHANGED <<lower,physical,accepted,semantic,cancelled,index,pin,sends,retries,published,actualPin,issued,submissions>>
PhysicalDelayJoin == /\ state="Waiting" /\ delayActive
                     /\ delayActive'=FALSE
                     /\ UNCHANGED <<state,event,lower,physical,accepted,semantic,cancelled,index,pin,sends,retries,published,actualPin,issued,submissions>>
Elapsed == /\ Next /\ event'="Elapsed" /\ ~delayActive /\ ~cancelled /\ ~lower /\ physical
           /\ index'=index+1 /\ retries'=retries+1 /\ issued'=FALSE
           /\ UNCHANGED <<lower,physical,delayActive,accepted,semantic,cancelled,pin,sends,published,actualPin,submissions>>
DelayFailed == /\ Next /\ event'="DelayFailed" /\ ~delayActive
               /\ UNCHANGED <<lower,physical,delayActive,accepted,semantic,cancelled,index,pin,sends,retries,published,actualPin,issued,submissions>>
Cancel == /\ state \notin {"Ready","Retired"} /\ ~cancelled /\ cancelled'=TRUE
          /\ UNCHANGED <<state,event,lower,physical,delayActive,accepted,semantic,index,pin,sends,retries,published,actualPin,issued,submissions>>
Abandon == /\ Next /\ event'="Abandon" /\ cancelled'=TRUE
           /\ UNCHANGED <<lower,physical,delayActive,accepted,semantic,index,pin,sends,retries,published,actualPin,issued,submissions>>
Retire == /\ Next /\ event'="Retire" /\ ~delayActive /\ physical
          /\ lower'=FALSE /\ physical'=TRUE
          /\ UNCHANGED <<delayActive,accepted,semantic,cancelled,index,pin,sends,retries,published,actualPin,issued,submissions>>
Replace == /\ state # "Retired" /\ published=1 /\ published'=2
           /\ UNCHANGED <<state,event,lower,physical,delayActive,accepted,semantic,cancelled,index,pin,sends,retries,actualPin,issued,submissions>>
SubmitRetry == /\ state="Opening" /\ index>0 /\ ~issued /\ ~cancelled
               /\ issued'=TRUE /\ submissions'=submissions+1 /\ actualPin'=pin
               /\ UNCHANGED <<state,event,lower,physical,delayActive,accepted,semantic,cancelled,index,pin,sends,retries,published>>
SafetyNext == Replace \/ SubmitRetry \/ Opened \/ Observe \/ Reject \/ RejectBeforeOpen \/ Finish \/ PhysicalLowerClose \/ Joined \/ JoinFailed
              \/ BeginDelay \/ PhysicalDelayJoin \/ Elapsed \/ DelayFailed \/ Cancel \/ Abandon \/ Retire
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
NoRetryAfterAcceptance == state \in {"JoiningRejected","Ready","Waiting"} => ~accepted /\ ~semantic
PhysicalBeforeRetry == state \in {"Opening","Ready","Waiting","Retired"} => physical /\ ~lower
BoundedAttempts == index < Limit /\ sends <= Limit /\ retries=index /\ submissions<=Limit
DelayBeforeOpen == state # "Waiting" => ~delayActive
PinnedGeneration == pin=1 /\ actualPin=pin
ExactIssue == submissions=index+(IF issued THEN 1 ELSE 0)
====
