---- MODULE HttpPoolSafety ----
EXTENDS HttpPoolPhase, Naturals
VARIABLES transfers, handles, anchor, last, priorState, priorHandles
Cap == 2
vars == <<state,event,transfers,handles,anchor,last,priorState,priorHandles>>
SafetyInit ==
  /\ Init /\ transfers=0 /\ handles=0 /\ anchor=FALSE
  /\ last="init" /\ priorState=state /\ priorHandles=0
InitHandle ==
  /\ state="Creating" /\ handles<3 /\ handles'=handles+1 /\ anchor'=TRUE
  /\ last'="init_handle" /\ UNCHANGED <<state,event,transfers>>
Ready ==
  /\ state="Creating" /\ handles=3 /\ Next /\ event'="Ready"
  /\ last'="ready" /\ UNCHANGED <<transfers,handles,anchor>>
InitFail ==
  /\ state="Creating" /\ Next /\ event'="CloseHandles"
  /\ last'="init_fail" /\ UNCHANGED <<transfers,handles,anchor>>
Submit ==
  /\ state="Open" /\ transfers<Cap /\ transfers'=transfers+1
  /\ last'="submit" /\ UNCHANGED <<state,event,handles,anchor>>
Retire ==
  /\ state="Open" /\ Next /\ event'="Retire"
  /\ last'="retire" /\ UNCHANGED <<transfers,handles,anchor>>
Stop ==
  /\ state \in {"Open","Retired"} /\ Next /\ event'="Stop"
  /\ last'="stop" /\ UNCHANGED <<transfers,handles,anchor>>
JoinTransfer ==
  /\ state \in {"Open","Retired","Stopping"} /\ transfers>0
  /\ transfers'=transfers-1 /\ last'="transfer_join"
  /\ UNCHANGED <<state,event,handles,anchor>>
AddPoll ==
  /\ state \in {"Open","Retired","Stopping"} /\ handles<4
  /\ handles'=handles+1 /\ last'="poll_add"
  /\ UNCHANGED <<state,event,transfers,anchor>>
DropPoll ==
  /\ state \in {"Open","Retired","Stopping"} /\ handles>3
  /\ handles'=handles-1 /\ last'="poll_drop"
  /\ UNCHANGED <<state,event,transfers,anchor>>
CloseHandles ==
  /\ state \in {"Retired","Stopping"} /\ transfers=0
  /\ Next /\ event'="CloseHandles" /\ last'="close_handles"
  /\ UNCHANGED <<transfers,handles,anchor>>
JoinHandle ==
  /\ state="Closing" /\ handles>1 /\ handles'=handles-1
  /\ last'="handle_join" /\ UNCHANGED <<state,event,transfers,anchor>>
Joined ==
  /\ state="Closing" /\ handles<=1 /\ Next /\ event'="Joined"
  /\ handles'=0 /\ anchor'=FALSE /\ last'="joined"
  /\ UNCHANGED transfers
SafetyNext ==
  /\ (InitHandle \/ Ready \/ InitFail \/ Submit \/ Retire \/ Stop \/ JoinTransfer
      \/ AddPoll \/ DropPoll \/ CloseHandles \/ JoinHandle \/ Joined)
  /\ priorState'=state /\ priorHandles'=handles
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
SubmitOnlyOpen == last="submit" => priorState="Open"
CloseNoTransfers == state \in {"Closing","Closed"} => transfers=0
AnchorUntilHandleJoin == handles>0 => anchor
JoinedOnlyAfterHandles == last="joined" => priorHandles<=1
OpenHasBaseHandles == state \in {"Open","Retired","Stopping"} => handles>=3
ClosedJoined == state="Closed" => handles=0 /\ ~anchor
====
