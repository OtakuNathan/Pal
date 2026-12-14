---- MODULE ChannelHubDirectorySafety ----
EXTENDS Naturals, FiniteSets
\* One physical endpoint name across successive pinned mounts. Hub
\* lifecycle and publication candidate edges use the generated relations.
VARIABLES mount, nextMount, retired, recovery, life, candidate, action,
          phase, publication, ticket, nextTicket, epoch, candidateEpoch,
          diagnostic, attempted, last, oldEpoch, oldMount
H == INSTANCE ChannelHubPhase WITH state <- candidate, event <- action
P == INSTANCE ChannelHubPublicationPhase WITH state <- phase, event <- publication
Limit == 3
vars == <<mount,nextMount,retired,recovery,life,candidate,action,phase,publication,ticket,nextTicket,
          epoch,candidateEpoch,diagnostic,attempted,last,oldEpoch,oldMount>>
Init ==
  /\ mount=0 /\ nextMount=1 /\ retired={} /\ recovery=FALSE
  /\ life="Absent" /\ H!Init /\ P!Init
  /\ ticket=0 /\ nextTicket=1 /\ epoch=0 /\ candidateEpoch=0
  /\ diagnostic=0 /\ attempted=0 /\ last="init" /\ oldEpoch=0 /\ oldMount=0
Ensure ==
  /\ mount=0 /\ nextMount<=Limit
  /\ H!Next /\ action'="Discover"
  /\ mount'=nextMount /\ nextMount'=nextMount+1
  /\ life'=candidate' /\ epoch'=0 /\ candidateEpoch'=0 /\ diagnostic'=0 /\ attempted'=mount'
  /\ nextTicket'=1 /\ last'="ensure"
  /\ UNCHANGED <<retired,recovery,phase,publication,ticket>>
Update ==
  /\ mount#0 /\ \E pin \in 1..Limit: pin=mount /\ attempted'=pin
  /\ diagnostic'=1-diagnostic /\ last'="update"
  /\ UNCHANGED <<mount,nextMount,retired,recovery,life,candidate,action,phase,publication,ticket,nextTicket,epoch,candidateEpoch>>
SelectRecovery ==
  /\ mount#0 /\ phase="Idle" /\ life \notin {"Absent","Removing"}
  /\ recovery'=TRUE /\ last'="recovery"
  /\ UNCHANGED <<mount,nextMount,retired,life,candidate,action,phase,publication,ticket,nextTicket,epoch,candidateEpoch,diagnostic,attempted>>
Prepare ==
  /\ mount#0 /\ nextTicket<=4 /\ epoch<Limit
  /\ P!Next /\ publication'="Prepare" /\ H!Next
  /\ action' \in {"BeginTransition","DetachComplete","TransitionFailed","BeginRemove","RemoveComplete"}
  /\ (~recovery \/ action' \notin {"BeginRemove","RemoveComplete"})
  /\ ticket'=nextTicket /\ nextTicket'=nextTicket+1
  /\ candidateEpoch'=IF action'="BeginTransition" /\ life#"Transitioning" THEN epoch+1 ELSE epoch
  /\ last'="prepare"
  /\ UNCHANGED <<mount,nextMount,retired,recovery,life,epoch,diagnostic,attempted>>
Commit ==
  /\ mount#0 /\ ticket#0 /\ P!Next /\ publication'="Commit"
  /\ \E pin \in 1..Limit: pin=mount /\ attempted'=pin
  /\ life'=candidate /\ epoch'=candidateEpoch /\ ticket'=0 /\ last'="commit"
  /\ UNCHANGED <<mount,nextMount,retired,recovery,candidate,action,nextTicket,candidateEpoch,diagnostic>>
Abort ==
  /\ mount#0 /\ ticket#0 /\ P!Next /\ publication'="Abort"
  /\ \E pin \in 1..Limit: pin=mount /\ attempted'=pin
  /\ candidate'=life /\ candidateEpoch'=epoch /\ ticket'=0 /\ last'="abort"
  /\ UNCHANGED <<mount,nextMount,retired,recovery,life,action,nextTicket,epoch,diagnostic>>
Erase ==
  /\ mount#0 /\ phase="Idle" /\ life="Absent" /\ ~recovery
  /\ \E pin \in 1..Limit: pin=mount /\ attempted'=pin
  /\ retired'=retired \cup {mount} /\ mount'=0
  /\ last'="erase"
  /\ UNCHANGED <<nextMount,recovery,life,candidate,action,phase,publication,ticket,nextTicket,epoch,candidateEpoch,diagnostic>>
Next ==
  /\ (Ensure \/ Update \/ SelectRecovery \/ Prepare \/ Commit \/ Abort \/ Erase)
  /\ oldEpoch'=epoch /\ oldMount'=mount
Spec == Init /\ [][Next]_vars
NoReusedMount == mount=0 \/ mount \notin retired
ExactPin == last \in {"update","commit","abort","erase"} => attempted=oldMount
CommittedEpoch == last \in {"prepare","abort","update","recovery","erase"} => epoch=oldEpoch
RecoverySafe == recovery => mount#0 /\ life \notin {"Removing","Absent"} /\ candidate \notin {"Removing","Absent"}
ExactCandidate == phase="Idle" => candidate=life /\ candidateEpoch=epoch /\ ticket=0
FreshEpoch == last="ensure" => epoch=0 /\ diagnostic=0
====
