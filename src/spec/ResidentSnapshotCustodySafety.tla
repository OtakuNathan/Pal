---- MODULE ResidentSnapshotCustodySafety ----
EXTENDS SnapshotLedgerPhase

VARIABLES offered, valid, restored, nodes, owners, released, ready,
          historyExact, sourceExact, payloadExact, persisted, last, retired

(* The authenticated original includes one retained historical reference
   and one unbound record, e.g. interrupted or previously detached state.
   The passive graph mounts no filesystem access or reclamation effects. *)
Original == {"history", "unbound"}
Survivors == {"history"}

SafetyInit ==
  /\ Init
  /\ offered=FALSE /\ valid=FALSE /\ restored=FALSE
  /\ nodes={} /\ owners={} /\ released=FALSE /\ ready=FALSE
  /\ historyExact=FALSE /\ sourceExact=FALSE /\ payloadExact=FALSE /\ persisted={}
  /\ last="init" /\ retired=FALSE

Offer ==
  /\ ~offered
  /\ offered'=TRUE /\ valid' \in BOOLEAN /\ last'="offer"
  /\ UNCHANGED <<state,event,restored,nodes,owners,released,ready,historyExact,sourceExact,payloadExact,persisted,retired>>

Restore ==
  /\ offered /\ valid /\ ~restored
  /\ restored'=TRUE /\ nodes'=Original /\ last'="restore"
  /\ UNCHANGED <<state,event,offered,valid,owners,released,ready,historyExact,sourceExact,payloadExact,persisted,retired>>

Bind ==
  /\ restored /\ owners={}
  /\ Survivors \subseteq nodes /\ owners'=Survivors /\ last'="bind"
  /\ UNCHANGED <<state,event,offered,valid,restored,nodes,released,ready,historyExact,sourceExact,payloadExact,persisted,retired>>

Disable ==
  /\ owners=Survivors /\ state="Active" /\ Next /\ event'="Disable"
  /\ last'="disable"
  /\ UNCHANGED <<offered,valid,restored,nodes,owners,released,ready,historyExact,sourceExact,payloadExact,persisted,retired>>

Finish ==
  /\ restored /\ owners=Survivors /\ state="Conservative" /\ ~released
  /\ released'=TRUE /\ last'="finish"
  /\ UNCHANGED <<state,event,offered,valid,restored,nodes,owners,ready,historyExact,sourceExact,payloadExact,persisted,retired>>

Publish ==
  /\ released /\ ~ready /\ owners=Survivors /\ state="Conservative"
  /\ ready'=TRUE /\ last'="publish"
  /\ UNCHANGED <<state,event,offered,valid,restored,nodes,owners,released,historyExact,sourceExact,payloadExact,persisted,retired>>

Capture ==
  /\ ready
  /\ historyExact' \in BOOLEAN /\ sourceExact' \in BOOLEAN /\ payloadExact' \in BOOLEAN /\ last'="capture"
  /\ UNCHANGED <<state,event,offered,valid,restored,nodes,owners,released,ready,persisted,retired>>

Save ==
  /\ ready /\ historyExact /\ sourceExact /\ payloadExact
  /\ persisted'=nodes /\ last'="save"
  /\ UNCHANGED <<state,event,offered,valid,restored,nodes,owners,released,ready,historyExact,sourceExact,payloadExact,retired>>

RefuseRetirement ==
  /\ ready /\ nodes#{}
  /\ last'="refuse_retirement"
  /\ UNCHANGED <<state,event,offered,valid,restored,nodes,owners,released,ready,historyExact,sourceExact,payloadExact,persisted,retired>>

Retire ==
  /\ ready /\ nodes={}
  /\ retired'=TRUE /\ last'="retire"
  /\ UNCHANGED <<state,event,offered,valid,restored,nodes,owners,released,ready,historyExact,sourceExact,payloadExact,persisted>>

SafetyNext == Offer \/ Restore \/ Bind \/ Disable \/ Finish \/ Publish \/ Capture \/ Save \/ RefuseRetirement \/ Retire
SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,offered,valid,restored,nodes,owners,released,ready,
  historyExact,sourceExact,payloadExact,persisted,last,retired>>

ValidatedInventory == restored => valid /\ nodes=Original
FinishProtected == released => owners=Survivors /\ state="Conservative"
PublicationProtected == ready => restored /\ released /\ owners=Survivors /\ state="Conservative"
ExactCheckpoint == last="save" => ready /\ historyExact /\ sourceExact /\ payloadExact
PreserveInventory == last="save" => persisted=Original
NoUnownedRetirement == retired => nodes={}
====
