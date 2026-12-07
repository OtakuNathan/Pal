---- MODULE CatalogueTerminalUsageSafety ----
EXTENDS Naturals
VARIABLES hostState, hostEvent, recoveryState, recoveryEvent,
          kind, scoped, reported, revision, rootJoined, admitted,
          responses, settled, published, publishedRevision
vars == <<hostState,hostEvent,recoveryState,recoveryEvent,kind,scoped,reported,
          revision,rootJoined,admitted,responses,settled,published,publishedRevision>>
H == INSTANCE ModelHostStreamPhase WITH state <- hostState, event <- hostEvent
R == INSTANCE ModelRecoveryTransactionPhase WITH state <- recoveryState, event <- recoveryEvent

Init ==
  /\ H!Init /\ R!Init
  /\ kind="none" /\ scoped \in BOOLEAN /\ reported \in BOOLEAN
  /\ revision=1 /\ rootJoined=FALSE /\ admitted=FALSE
  /\ responses=0 /\ settled=FALSE /\ published=FALSE /\ publishedRevision=0

Physical ==
  /\ H!Next
  /\ IF hostEvent'="PullJoined" /\ kind="none"
         THEN kind' \in {"none","stop","error","length"}
         ELSE UNCHANGED kind
  /\ responses'=IF kind'="none" THEN 0 ELSE 1
  /\ rootJoined'=(rootJoined \/ hostEvent'="Join")
  /\ UNCHANGED <<recoveryState,recoveryEvent,scoped,reported,revision,admitted,
                 settled,published,publishedRevision>>

Refresh ==
  /\ revision=1 /\ revision'=2
  /\ UNCHANGED <<hostState,hostEvent,recoveryState,recoveryEvent,kind,scoped,reported,
                 rootJoined,admitted,responses,settled,published,publishedRevision>>

Admit ==
  /\ rootJoined /\ kind#"none" /\ ~admitted
  /\ admitted'=TRUE
  /\ UNCHANGED <<hostState,hostEvent,recoveryState,recoveryEvent,kind,scoped,reported,
                 revision,rootJoined,responses,settled,published,publishedRevision>>

Recovery ==
  /\ admitted /\ kind="length" /\ ~settled
  /\ R!Next
  /\ IF recoveryState \in {"AwaitingEscalation","AwaitingContinuation"} /\ recoveryEvent' \in {"Truncated","Final"}
         THEN /\ responses=1 /\ responses'=2
         ELSE UNCHANGED responses
  /\ UNCHANGED <<hostState,hostEvent,kind,scoped,reported,revision,rootJoined,
                 admitted,settled,published,publishedRevision>>

Eligible == scoped /\ reported /\ revision=1 /\ responses=1 /\ kind#"error"
Finalize ==
  /\ admitted /\ ~settled
  /\ (kind#"length" \/ recoveryState="Completed")
  /\ settled'=TRUE
  /\ published'=Eligible
  /\ publishedRevision'=IF published' THEN revision ELSE 0
  /\ UNCHANGED <<hostState,hostEvent,recoveryState,recoveryEvent,kind,scoped,reported,
                 revision,rootJoined,admitted,responses>>

Next == Physical \/ Refresh \/ Admit \/ Recovery \/ Finalize
Spec == Init /\ [][Next]_vars
JoinedBeforePublication == published => rootJoined /\ admitted /\ settled
FinalBeforePublication == published /\ kind="length" => recoveryState="Completed"
ExactCatalogue == published => publishedRevision=1
SinglePhysicalResponse == published => responses=1
UsageEligible == published => scoped /\ reported /\ kind#"error"
====
