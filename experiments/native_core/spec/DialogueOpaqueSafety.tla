---- MODULE DialogueOpaqueSafety ----
EXTENDS DialoguePhase, Naturals
\* Composition guard model: actual native compact admission owns the
\* provider-specific effects; progress=0,1,2,3 abstracts its settled
\* effects (source count, compact submit, successor count), not a second
\* runtime transition relation.
VARIABLES next,pending,ready,claimed,priorPending,attempt,credit,submitted,
          carrier,terminal,failed,progress,candidate,last
vars == <<state,event,next,pending,ready,claimed,priorPending,attempt,credit,submitted,
          carrier,terminal,failed,progress,candidate,last>>
Limit == 20
SafetyInit ==
  /\ Init /\ next=1 /\ pending=0 /\ ready=FALSE /\ claimed=0 /\ priorPending=0
  /\ attempt=FALSE /\ credit=FALSE /\ submitted=0 /\ carrier=FALSE /\ terminal=FALSE
  /\ failed=FALSE /\ progress=0 /\ candidate=FALSE /\ last="init"
Arm(ev) ==
  /\ pending=0 /\ next<=Limit /\ Next /\ event'=ev
  /\ pending'=next /\ next'=next+1 /\ ready'=FALSE /\ UNCHANGED claimed
Claim ==
  /\ pending#0 /\ ready
  /\ \E ticket \in 1..Limit:
       /\ ticket=pending /\ claimed'=ticket
  /\ pending'=0 /\ ready'=FALSE /\ UNCHANGED next
Keep == UNCHANGED <<attempt,credit,submitted,carrier,terminal,failed,progress,candidate>>
Boot ==
  /\ Next /\ event' \in {"Restore","Restored"} /\ last'="boot"
  /\ UNCHANGED <<next,pending,ready,claimed>> /\ Keep
Bind ==
  /\ Arm("BindCompact") /\ last'="bind"
  /\ attempt'=FALSE /\ credit'=FALSE /\ submitted'=0 /\ carrier'=FALSE /\ terminal'=FALSE
  /\ failed'=FALSE /\ progress'=0 /\ candidate'=FALSE
Measure ==
  /\ Arm("MeasureCompact") /\ last'="measure" /\ Keep
Complete ==
  /\ pending#0 /\ ~ready /\ ready'=TRUE /\ last'="complete"
  /\ UNCHANGED <<state,event,next,pending,claimed>> /\ Keep
TakeBinding ==
  /\ state="CompactBinding" /\ Claim /\ last'="take"
  /\ UNCHANGED <<state,event>> /\ Keep
TakeMeasure ==
  /\ state="CompactPreparing" /\ Claim /\ last'="take"
  /\ attempt'=TRUE /\ UNCHANGED <<state,event,credit,submitted,carrier,terminal,failed,progress,candidate>>
Drive ==
  /\ attempt /\ ~failed /\ ~carrier /\ ~credit
  /\ Arm("DriveOpaque") /\ last'="drive" /\ Keep
TakeReady ==
  /\ state="OpaqueDriving" /\ progress=1 /\ submitted=0 /\ ~carrier /\ Claim
  /\ credit'=TRUE /\ last'="take"
  /\ UNCHANGED <<state,event,attempt,submitted,carrier,terminal,failed,progress,candidate>>
Submit ==
  /\ attempt /\ credit /\ submitted=0 /\ ~carrier /\ ~failed
  /\ Arm("DriveOpaque") /\ submitted'=submitted+1 /\ credit'=FALSE /\ last'="submit"
  /\ UNCHANGED <<attempt,carrier,terminal,failed,progress,candidate>>
TakeCarrier ==
  /\ state="OpaqueDriving" /\ progress<3 /\ ~carrier /\ ~credit
  /\ (progress=1 => submitted=1)
  /\ Claim /\ carrier'=TRUE /\ terminal'=FALSE /\ last'="take"
  /\ UNCHANGED <<state,event,attempt,credit,submitted,failed,progress,candidate>>
\* A count may settle from exact cached evidence without a physical
\* carrier. The receipt still precedes the next effect.
TakeLocalCount ==
  /\ state="OpaqueDriving" /\ progress \in {0,2} /\ ~carrier /\ Claim
  /\ progress'=progress+1 /\ last'="take"
  /\ UNCHANGED <<state,event,attempt,credit,submitted,carrier,terminal,failed,candidate>>
TakeProgramFailure ==
  /\ state="OpaqueDriving" /\ Claim /\ failed'=TRUE /\ last'="take"
  /\ UNCHANGED <<state,event,attempt,credit,submitted,carrier,terminal,progress,candidate>>
Observe ==
  /\ carrier /\ ~terminal /\ ~failed /\ Arm("ObserveOpaque") /\ last'="observe" /\ Keep
TakeObserve ==
  /\ state="OpaqueObserving" /\ Claim /\ terminal' \in BOOLEAN /\ failed' \in BOOLEAN
  /\ last'="take" /\ UNCHANGED <<state,event,attempt,credit,submitted,carrier,progress,candidate>>
Join ==
  /\ carrier /\ (terminal \/ failed) /\ Arm("JoinOpaque") /\ last'="join" /\ Keep
TakeJoin ==
  /\ state="OpaqueJoining" /\ Claim /\ carrier'=FALSE /\ terminal'=FALSE
  /\ progress'=IF terminal /\ ~failed THEN progress+1 ELSE progress
  /\ last'="take" /\ UNCHANGED <<state,event,attempt,credit,submitted,failed,candidate>>
TakeFinal ==
  /\ state="OpaqueDriving" /\ progress=3 /\ submitted=1 /\ ~carrier /\ Claim
  /\ attempt'=FALSE /\ candidate' \in BOOLEAN /\ last'="take"
  /\ UNCHANGED <<state,event,credit,submitted,carrier,terminal,failed,progress>>
Archive ==
  /\ candidate /\ ~attempt /\ ~carrier
  /\ Arm("ArchiveCompact") /\ last'="archive" /\ Keep
Abort ==
  /\ attempt /\ failed /\ ~carrier /\ Arm("FinishOpaque") /\ last'="abort" /\ Keep
TakeAbort ==
  /\ state="OpaqueFinishing" /\ Claim /\ attempt'=FALSE /\ last'="take"
  /\ UNCHANGED <<state,event,credit,submitted,carrier,terminal,failed,progress,candidate>>
Finish ==
  /\ pending=0 /\ ~attempt /\ ~carrier /\ Next /\ event'="Finish" /\ last'="finish"
  /\ UNCHANGED <<next,pending,ready,claimed>> /\ Keep
End ==
  /\ pending=0 /\ Next /\ event' \in {"Fault","Close"} /\ last'="end"
  /\ UNCHANGED <<next,pending,ready,claimed>> /\ Keep
SafetyNext ==
  /\ (Boot \/ Bind \/ Measure \/ Complete \/ TakeBinding \/ TakeMeasure \/ Drive \/ TakeReady \/ Submit \/ TakeCarrier
       \/ TakeLocalCount \/ TakeProgramFailure \/ Observe \/ TakeObserve \/ Join \/ TakeJoin \/ TakeFinal \/ Archive \/ Abort \/ TakeAbort \/ Finish \/ End)
  /\ priorPending'=pending
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactJoin == last="take" => claimed=priorPending
SingleSubmission == submitted<=1
NoAdvanceWithCarrier == last \in {"drive","submit","abort","archive","finish"} => ~carrier
ArchiveAfterFinal == state="CompactArchiving" => candidate /\ ~attempt /\ progress=3 /\ submitted=1 /\ ~carrier
ReadyAfterSettlement == state="Ready" => ~attempt /\ ~carrier /\ pending=0
SingleCredit == ready => pending#0
====
