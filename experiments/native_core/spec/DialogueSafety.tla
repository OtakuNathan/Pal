---- MODULE DialogueSafety ----
EXTENDS DialoguePhase, Naturals
\* The real model and storage lanes own physical receipts. These bounded
\* companion variables describe the consumer's one exact outstanding credit.
VARIABLES next, pending, ready, claimed, priorPending, revision, observedRevision,
          measured, stopped, stream, terminal, joined, closed, accepted, durable, last
Limit == 9
vars == <<state,event,next,pending,ready,claimed,priorPending,revision,observedRevision,
          measured,stopped,stream,terminal,joined,closed,accepted,durable,last>>
SafetyInit ==
  /\ Init /\ next=1 /\ pending=0 /\ ready=FALSE /\ claimed=0 /\ priorPending=0
  /\ revision=0 /\ observedRevision=0 /\ measured=FALSE /\ stopped=FALSE
  /\ stream=FALSE /\ terminal=FALSE /\ joined=FALSE /\ closed=FALSE /\ accepted=FALSE
  /\ durable=FALSE /\ last="init"
Arm ==
  /\ pending=0 /\ next<=Limit
  /\ pending'=next /\ next'=next+1 /\ ready'=FALSE
Claim ==
  /\ pending#0 /\ ready
  /\ \E ticket \in 1..Limit:
       /\ ticket=pending /\ claimed'=ticket
  /\ pending'=0 /\ ready'=FALSE /\ UNCHANGED next

Restore ==
  /\ Next /\ event'="Restore" /\ Arm /\ last'="restore"
  /\ UNCHANGED <<claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
Complete ==
  /\ pending#0 /\ ~ready /\ ready'=TRUE /\ last'="complete"
  /\ UNCHANGED <<state,event,next,pending,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
TakeRestore ==
  /\ state="Restoring" /\ Claim /\ Next /\ event'="Restored" /\ last'="take"
  /\ UNCHANGED <<revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
Control ==
  /\ Next /\ event'="Control" /\ Arm /\ last'="control"
  /\ UNCHANGED <<claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
TakeControl ==
  /\ state="Controlling" /\ Claim /\ Next /\ event'="Finish" /\ last'="take"
  /\ UNCHANGED <<revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
Begin ==
  /\ Next /\ event'="Begin" /\ pending=0
  /\ revision'=0 /\ observedRevision'=0 /\ measured'=FALSE /\ stopped'=FALSE
  /\ stream'=FALSE /\ terminal'=FALSE /\ joined'=FALSE /\ closed'=FALSE /\ accepted'=FALSE /\ durable'=FALSE
  /\ last'="begin" /\ UNCHANGED <<next,pending,ready,claimed>>
Measure ==
  /\ state="Preparing" /\ (~measured \/ observedRevision#revision) /\ ~closed
  /\ Next /\ event'="Measure" /\ Arm /\ observedRevision'=revision /\ measured'=FALSE /\ last'="measure"
  /\ UNCHANGED <<claimed,revision,stopped,stream,terminal,joined,closed,accepted,durable>>
TakeMeasure ==
  /\ state="Preparing" /\ Claim /\ measured'=TRUE /\ last'="take"
  /\ UNCHANGED <<state,event,revision,observedRevision,stopped,stream,terminal,joined,closed,accepted,durable>>
Clarify ==
  /\ state="Preparing" /\ pending#0 /\ revision<1 /\ ~stopped
  /\ revision'=revision+1 /\ last'="clarify"
  /\ UNCHANGED <<state,event,next,pending,ready,claimed,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
Stop ==
  /\ state \in {"Preparing","Opening","Observing","Joining"} /\ pending#0
  /\ stopped'=TRUE /\ last'="stop"
  /\ UNCHANGED <<state,event,next,pending,ready,claimed,revision,observedRevision,measured,stream,terminal,joined,closed,accepted,durable>>
Open ==
  /\ state="Preparing" /\ measured /\ ~closed
  /\ observedRevision=revision /\ ~stopped
  /\ Next /\ event'="Open" /\ Arm /\ last'="open"
  /\ UNCHANGED <<claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
TakeOpen ==
  /\ state="Opening" /\ Claim /\ stream' \in BOOLEAN /\ last'="take"
  /\ UNCHANGED <<state,event,revision,observedRevision,measured,stopped,terminal,joined,closed,accepted,durable>>
Observe ==
  /\ stream /\ ~terminal /\ Next /\ event'="Observe" /\ Arm /\ last'="observe"
  /\ UNCHANGED <<claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
TakeObserve ==
  /\ state="Observing" /\ Claim /\ terminal' \in BOOLEAN /\ last'="take"
  /\ UNCHANGED <<state,event,revision,observedRevision,measured,stopped,stream,joined,closed,accepted,durable>>
Join ==
  /\ stream /\ Next /\ event'="Join" /\ Arm /\ last'="join"
  /\ UNCHANGED <<claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
TakeJoin ==
  /\ state="Joining" /\ Claim /\ stream'=FALSE /\ joined'=TRUE /\ last'="take"
  /\ UNCHANGED <<state,event,revision,observedRevision,measured,stopped,terminal,closed,accepted,durable>>

\* An ordinary accepted reply requires the exact terminal physical join.
\* Abort/failure may close without any provider submission; no automatic
\* Open action follows a failure or a stop.
CloseRecord ==
  /\ state \in {"Preparing","Opening","Joining"} /\ pending=0 /\ ~stream /\ ~closed
  /\ closed'=TRUE
  /\ accepted'= (joined /\ terminal /\ ~stopped)
  /\ last'="close-record"
  /\ UNCHANGED <<state,event,next,pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,durable>>
Save ==
  /\ closed /\ pending=0 /\ ~stream /\ Next /\ event'="Save" /\ Arm /\ last'="save"
  /\ UNCHANGED <<claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
TakeSave ==
  /\ state="Saving" /\ Claim /\ Next /\ event' \in {"Finish","Fault"}
  /\ durable'=(event'="Finish") /\ last'="take"
  /\ UNCHANGED <<revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted>>
Close ==
  /\ pending=0 /\ ~stream /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<next,pending,ready,claimed,revision,observedRevision,measured,stopped,stream,terminal,joined,closed,accepted,durable>>
SafetyNext ==
  /\ (Restore \/ Complete \/ TakeRestore \/ Control \/ TakeControl \/ Begin \/ Measure \/ TakeMeasure \/ Clarify \/ Stop \/ Open \/ TakeOpen
       \/ Observe \/ TakeObserve \/ Join \/ TakeJoin \/ CloseRecord \/ Save \/ TakeSave \/ Close)
  /\ priorPending'=pending
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactJoin == last="take" => claimed=priorPending
NoStalePreparation == last="open" => observedRevision=revision
NoOpenAfterStop == last="open" => ~stopped
AcceptedAfterJoin == accepted => joined /\ terminal /\ ~stopped /\ ~stream
SaveAfterClose == state="Saving" \/ durable => closed
SingleCredit == (ready => pending#0) /\ (state \in {"Ready","Closed"} => pending=0 /\ ~stream)
====
