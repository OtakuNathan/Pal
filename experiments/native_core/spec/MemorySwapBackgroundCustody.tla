---- MODULE MemorySwapBackgroundCustody ----
EXTENDS MemorySwapBackgroundPhase
\* The generated relation owns slot lifecycle. These payload facts track
\* the one outstanding FF physical receipt and retained image/root.
VARIABLES work, stopping, retired, launchReply, pauseReply, pauseJoined
vars == <<state,event,work,stopping,retired,launchReply,pauseReply,pauseJoined>>
SlotInit ==
  /\ Init /\ work="none" /\ stopping=FALSE /\ retired=FALSE
  /\ launchReply=FALSE /\ pauseReply=FALSE /\ pauseJoined=FALSE
Start ==
  /\ ~stopping /\ ~retired /\ work="none"
  /\ Next /\ event'="Begin"
  /\ work'="launch" /\ launchReply'=TRUE /\ pauseJoined'=FALSE
  /\ UNCHANGED <<stopping,retired,pauseReply>>
ContinueWork ==
  /\ ~retired /\ work \in {"launch","batch"}
  /\ Next /\ event'="Continue"
  /\ work'=(IF state'="Running" THEN "batch" ELSE "interrupt")
  /\ launchReply'=FALSE /\ pauseJoined'=FALSE
  /\ UNCHANGED <<stopping,retired,pauseReply>>
RequestPause ==
  /\ ~stopping /\ ~retired /\ work="batch"
  /\ Next /\ event'="Pause"
  /\ pauseReply'=TRUE
  /\ UNCHANGED <<work,stopping,retired,launchReply,pauseJoined>>
JoinBeforePause ==
  /\ work="batch" /\ ~retired
  /\ Next /\ event'="Joined"
  /\ work'="pause" /\ pauseJoined'=TRUE
  /\ UNCHANGED <<stopping,retired,launchReply,pauseReply>>
RequestStop ==
  /\ ~stopping /\ ~retired /\ stopping'=TRUE
  /\ IF state \in {"Launching","Running"} THEN Next /\ event'="Stop" ELSE UNCHANGED <<state,event>>
  /\ UNCHANGED <<work,retired,launchReply,pauseReply,pauseJoined>>
Finish ==
  /\ ~retired /\ work#"none"
  /\ Next /\ event'="Terminal"
  /\ work'="none" /\ launchReply'=FALSE /\ pauseReply'=FALSE /\ pauseJoined'=FALSE
  /\ UNCHANGED <<stopping,retired>>
Retire ==
  /\ stopping /\ ~retired /\ state="Idle" /\ work="none"
  /\ retired'=TRUE
  /\ UNCHANGED <<state,event,work,stopping,launchReply,pauseReply,pauseJoined>>
SlotNext == Start \/ ContinueWork \/ RequestPause \/ JoinBeforePause \/ RequestStop \/ Finish \/ Retire
SlotSpec == SlotInit /\ [][SlotNext]_vars
OneSlot == (state="Idle") <=> (work="none")
LaunchCustody == launchReply <=> state \in {"Launching","StopLaunching"}
PauseCustody == pauseReply <=> state \in {"PausePending","PauseWork"}
PauseAfterJoin == work="pause" => state="PauseWork" /\ pauseJoined
NoNewBatchAfterStop == (event="Continue" /\ work="batch") => ~stopping
RetiredOnlyIdle == retired => state="Idle" /\ work="none" /\ ~launchReply /\ ~pauseReply
====
