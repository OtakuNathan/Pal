---- MODULE ResidentJournalSafety ----
EXTENDS ResidentJournalPhase, Naturals
VARIABLES cursor, visible, durable, readers, last, priorCursor, priorVisible, priorState, priorReaders, authorized
Limit == 3
SafetyInit ==
  /\ Init /\ cursor=0 /\ visible=0 /\ durable=0 /\ readers=0
  /\ last="init" /\ priorCursor=0 /\ priorVisible=0 /\ priorState=state /\ priorReaders=0 /\ authorized=FALSE

Load ==
  /\ state#"Closed" /\ Next /\ event'="Load"
  /\ cursor'=visible /\ last'="load" /\ authorized'=FALSE
  /\ UNCHANGED <<visible,durable,readers>>

Commit ==
  /\ state="Ready" /\ cursor=visible /\ readers=0 /\ visible<Limit
  /\ Next /\ event'="Commit"
  /\ visible'=visible+1 /\ durable'=visible' /\ cursor'=visible'
  /\ last'="commit" /\ authorized'=FALSE /\ UNCHANGED readers

Unknown ==
  /\ state="Ready" /\ cursor=visible /\ readers=0 /\ visible<Limit
  /\ Next /\ event'="Unknown"
  /\ visible' \in {visible,visible+1}
  /\ last'="unknown" /\ authorized'=FALSE
  /\ UNCHANGED <<cursor,durable,readers>>

Reset ==
  /\ state#"Closed" /\ readers=0 /\ visible<Limit /\ cursor<Limit
  /\ \E operator \in BOOLEAN:
       /\ operator
       /\ authorized'=operator
       /\ Next /\ event'="ResetCommit"
       /\ visible'=1+IF cursor>visible THEN cursor ELSE visible
       /\ durable'=visible' /\ cursor'=visible' /\ last'="reset"
  /\ UNCHANGED readers

ResetUnknown ==
  /\ state#"Closed" /\ readers=0 /\ visible<Limit /\ cursor<Limit
  /\ \E operator \in BOOLEAN:
       /\ operator /\ authorized'=operator
       /\ Next /\ event'="ResetUnknown"
       /\ visible' \in {visible,1+IF cursor>visible THEN cursor ELSE visible}
       /\ last'="reset_unknown"
  /\ UNCHANGED <<cursor,durable,readers>>

OtherWriter ==
  /\ readers=0 /\ visible<Limit
  /\ visible'=visible+1 /\ durable'=visible'
  /\ last'="other" /\ authorized'=FALSE
  /\ UNCHANGED <<cursor,state,event,readers>>

Pin ==
  /\ readers<2 /\ readers'=readers+1 /\ last'="pin" /\ authorized'=FALSE
  /\ UNCHANGED <<cursor,visible,durable,state,event>>

Unpin ==
  /\ readers>0 /\ readers'=readers-1 /\ last'="unpin" /\ authorized'=FALSE
  /\ UNCHANGED <<cursor,visible,durable,state,event>>

Fault ==
  /\ Next /\ event'="Fault"
  /\ last'="fault" /\ authorized'=FALSE
  /\ UNCHANGED <<cursor,visible,durable,readers>>

Close ==
  /\ Next /\ event'="Close"
  /\ last'="close" /\ authorized'=FALSE
  /\ UNCHANGED <<cursor,visible,durable,readers>>

(* Process loss creates a new owner; a head which was renamed but not
   synchronized may disappear. Authenticated committed data comes first. *)
Crash ==
  /\ readers=0
  /\ state'="Cold" /\ event'="NONE" /\ cursor'=0 /\ visible'=durable
  /\ last'="crash" /\ authorized'=FALSE /\ UNCHANGED <<durable,readers>>

SafetyNext ==
  /\ (Load \/ Commit \/ Unknown \/ Reset \/ ResetUnknown \/ OtherWriter \/ Pin \/ Unpin \/ Fault \/ Close \/ Crash)
  /\ priorCursor'=cursor /\ priorVisible'=visible /\ priorState'=state /\ priorReaders'=readers

SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,cursor,visible,durable,readers,last,priorCursor,priorVisible,priorState,priorReaders,authorized>>
ExactCommit == last="commit" => priorState="Ready" /\ priorCursor=priorVisible /\ cursor=priorVisible+1
UnknownKeepsCursor == last \in {"unknown","reset_unknown"} => cursor=priorCursor
NoAdvanceWithoutEvidence == cursor#priorCursor => last \in {"load","commit","reset","crash","init"}
WriterFenced == last \in {"commit","unknown","reset","reset_unknown","other"} => priorReaders=0
ResetAuthorized == last \in {"reset","reset_unknown"} => authorized
DurableVisible == durable<=visible
ClosedNoMutation == priorState="Closed" /\ last#"crash" => state="Closed" /\ cursor=priorCursor
====
