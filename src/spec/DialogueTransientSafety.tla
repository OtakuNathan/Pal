---- MODULE DialogueTransientSafety ----
EXTENDS SideQuestionPhase, Naturals
\* Side questions borrow a closed selection. Isolated text carries its own input.
\* Main history and checkpoint are not effect targets of this operation.
\* The generated side-question phase governs the physical receipt sequence.
VARIABLES credit, next, ready, measured, measureOnly, stopped, stream, terminal, joined,
          accepted, historyWrites, checkpointWrites, last
Limit == 8
vars == <<state,event,credit,next,ready,measured,measureOnly,stopped,stream,terminal,joined,
          accepted,historyWrites,checkpointWrites,last>>
SideInit ==
  /\ state="Idle" /\ event="NONE" /\ credit=0 /\ next=1 /\ ready=FALSE
  /\ measureOnly=FALSE /\ measured=FALSE /\ stopped=FALSE /\ stream=FALSE /\ terminal=FALSE /\ joined=FALSE
  /\ accepted=FALSE /\ historyWrites=0 /\ checkpointWrites=0 /\ last="init"
Arm == /\ credit=0 /\ next<=Limit /\ credit'=next /\ next'=next+1 /\ ready'=FALSE
Take == /\ credit#0 /\ ready /\ credit'=0 /\ ready'=FALSE /\ UNCHANGED next
Begin ==
  /\ state="Idle" /\ credit=0 /\ Next /\ event'="Begin"
  /\ measureOnly' \in BOOLEAN
  /\ measured'=FALSE /\ stopped'=FALSE /\ stream'=FALSE /\ terminal'=FALSE /\ joined'=FALSE /\ accepted'=FALSE
  /\ last'="begin" /\ UNCHANGED <<credit,next,ready>>
Measure ==
  /\ state="Preparing" /\ ~measured /\ ~stopped /\ Next /\ event'="Measure" /\ Arm /\ last'="measure"
  /\ UNCHANGED <<measured,stopped,stream,terminal,joined,accepted>>
Physical ==
  /\ credit#0 /\ ~ready /\ ready'=TRUE /\ last'="physical"
  /\ UNCHANGED <<state,event,credit,next,measured,stopped,stream,terminal,joined,accepted>>
TakeMeasure ==
  /\ state="Preparing" /\ Take /\ measured'\in BOOLEAN /\ last'="take"
  /\ UNCHANGED <<state,event,stopped,stream,terminal,joined,accepted>>
Open ==
  /\ state="Preparing" /\ measured /\ ~measureOnly /\ ~stopped /\ Next /\ event'="Open" /\ Arm /\ last'="open"
  /\ UNCHANGED <<measured,stopped,stream,terminal,joined,accepted>>
TakeOpen ==
  /\ state="Opening" /\ Take /\ stream'\in BOOLEAN /\ last'="take"
  /\ UNCHANGED <<state,event,measured,stopped,terminal,joined,accepted>>
Observe ==
  /\ stream /\ ~terminal /\ Next /\ event'="Observe" /\ Arm /\ last'="observe"
  /\ UNCHANGED <<measured,stopped,stream,terminal,joined,accepted>>
TakeObserve ==
  /\ state="Observing" /\ Take /\ terminal'\in BOOLEAN /\ last'="take"
  /\ UNCHANGED <<state,event,measured,stopped,stream,joined,accepted>>
Join ==
  /\ stream /\ Next /\ event'="Join" /\ Arm /\ last'="join"
  /\ UNCHANGED <<measured,stopped,stream,terminal,joined,accepted>>
TakeJoin ==
  /\ state="Joining" /\ Take /\ stream'=FALSE /\ joined'=TRUE /\ last'="take"
  /\ UNCHANGED <<state,event,measured,stopped,terminal,accepted>>
ReadBatch ==
  /\ state="Joining" /\ joined /\ terminal /\ ~stopped /\ ~measureOnly /\ ~stream
  /\ Next /\ event'="ReadBatch" /\ Arm /\ last'="read"
  /\ UNCHANGED <<measured,stopped,stream,terminal,joined,accepted>>
TakeBatch ==
  /\ state="Tools" /\ Take /\ last'="take"
  /\ UNCHANGED <<state,event,measured,stopped,stream,terminal,joined,accepted>>
Resume ==
  /\ state="Tools" /\ credit=0 /\ ~stopped /\ Next /\ event'="Resume"
  /\ measured'=FALSE /\ terminal'=FALSE /\ joined'=FALSE /\ last'="resume"
  /\ UNCHANGED <<credit,next,ready,stopped,stream,accepted>>
Stop ==
  /\ state\in {"Preparing","Opening","Observing","Joining","Tools"} /\ credit#0
  /\ stopped'=TRUE /\ last'="stop"
  /\ UNCHANGED <<state,event,credit,next,ready,measured,stream,terminal,joined,accepted>>
Finish ==
  /\ state\in {"Preparing","Opening","Joining","Tools"} /\ (state#"Tools" \/ stopped) /\ credit=0 /\ ~stream
  /\ Next /\ event'="Finish"
  /\ accepted'= (joined /\ terminal /\ ~stopped)
  /\ last'="finish" /\ UNCHANGED <<credit,next,ready,measured,stopped,stream,terminal,joined>>
ContinueSide ==
  /\ UNCHANGED measureOnly
  /\ (Measure \/ Physical \/ TakeMeasure \/ Open \/ TakeOpen \/ Observe
      \/ TakeObserve \/ Join \/ TakeJoin \/ ReadBatch \/ TakeBatch \/ Resume \/ Stop \/ Finish)
SideNext ==
  /\ (Begin \/ ContinueSide)
  /\ UNCHANGED <<historyWrites,checkpointWrites>>
SideSpec == SideInit /\ [][SideNext]_vars
ReadAfterJoin == state="Tools" => joined /\ terminal /\ ~stream /\ ~measureOnly /\ ~accepted
NoPublication == historyWrites=0 /\ checkpointWrites=0 /\ state#"Saving"
ExactPhysicalFinish == accepted => joined /\ terminal /\ ~stopped /\ ~stream /\ state="Idle"
NoOpenAfterStop == last="open" => ~stopped
NoSubmissionOnMeasure == measureOnly => state \in {"Idle","Preparing"} /\ ~stream /\ ~accepted /\ ~joined
SingleCredit == (ready => credit#0) /\ (state="Idle" => credit=0 /\ ~stream)
====
