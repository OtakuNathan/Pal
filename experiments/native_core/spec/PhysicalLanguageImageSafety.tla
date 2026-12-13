---- MODULE PhysicalLanguageImageSafety ----
EXTENDS LocalResidentTextPhase, Naturals
\* Two selected physical slots, possibly none. The actual Native generated
\* resident/channel phase owns startup and teardown. OS and interpreter
\* effects below are abstract physical receipts.
Slots == 1..2
VARIABLES selected, loaded, initialized, created, joined, debt, objects,
          finalized, unloaded, disposition
vars == <<state,event,selected,loaded,initialized,created,joined,debt,objects,finalized,unloaded,disposition>>
Facts == <<selected,loaded,initialized,created,joined,debt,objects,finalized,unloaded,disposition>>
ImageInit ==
  /\ Init /\ selected \in SUBSET Slots
  /\ loaded=FALSE /\ initialized=FALSE /\ created={} /\ joined={} /\ debt={}
  /\ objects={} /\ finalized=FALSE /\ unloaded=FALSE /\ disposition="none"
Load ==
  /\ state="Fresh" /\ selected#{} /\ ~loaded
  /\ loaded'=TRUE
  /\ UNCHANGED <<state,event,selected,initialized,created,joined,debt,objects,finalized,unloaded,disposition>>
Initialize ==
  /\ state="Fresh" /\ loaded /\ ~initialized
  /\ initialized'=TRUE
  /\ UNCHANGED <<state,event,selected,loaded,created,joined,debt,objects,finalized,unloaded,disposition>>
Create ==
  /\ state="Fresh" /\ initialized
  /\ \E slot \in selected \ created:
       /\ created'=created \cup {slot} /\ objects'=objects \cup {slot}
  /\ UNCHANGED <<state,event,selected,loaded,initialized,joined,debt,finalized,unloaded,disposition>>
Start ==
  /\ created=selected /\ Next /\ event'="Start" /\ UNCHANGED Facts
Stop ==
  /\ Next /\ event'="Stop" /\ UNCHANGED Facts
Close ==
  /\ Next /\ event'="Close" /\ UNCHANGED Facts
JoinPort ==
  /\ state="Closing"
  /\ \E slot \in created \ joined:
       /\ joined'=joined \cup {slot} /\ debt' \in {debt,debt \cup {slot}}
  /\ UNCHANGED <<state,event,selected,loaded,initialized,created,objects,finalized,unloaded,disposition>>
Destroy ==
  /\ state="Closing" /\ joined=created /\ objects#{}
  /\ objects'={}
  /\ UNCHANGED <<state,event,selected,loaded,initialized,created,joined,debt,finalized,unloaded,disposition>>
Finalize ==
  /\ state="Closing" /\ initialized /\ ~finalized
  /\ joined=created /\ objects={} /\ debt={}
  /\ finalized'=TRUE
  /\ UNCHANGED <<state,event,selected,loaded,initialized,created,joined,debt,objects,unloaded,disposition>>
Unload ==
  /\ state="Closing" /\ loaded /\ ~unloaded
  /\ (finalized \/ ~initialized) /\ objects={} /\ debt={}
  /\ loaded'=FALSE /\ unloaded'=TRUE
  /\ UNCHANGED <<state,event,selected,initialized,created,joined,debt,objects,finalized,disposition>>
Settle ==
  /\ state="Closing" /\ disposition="none" /\ joined=created /\ objects={}
  /\ ( /\ debt={} /\ ~loaded /\ disposition'="clean"
       \/ /\ debt#{} /\ loaded /\ disposition'="failed" )
  /\ UNCHANGED <<state,event,selected,loaded,initialized,created,joined,debt,objects,finalized,unloaded>>
JoinGroup ==
  /\ disposition#"none" /\ Next /\ event'="Joined" /\ UNCHANGED Facts
ImageNext == Load \/ Initialize \/ Create \/ Start \/ Stop \/ Close \/ JoinPort \/ Destroy \/ Finalize \/ Unload \/ Settle \/ JoinGroup
ImageSpec == ImageInit /\ [][ImageNext]_vars
LazyImage == (loaded \/ initialized \/ unloaded) => selected#{}
FinalizeAfterPhysical == finalized => joined=created /\ objects={} /\ debt={}
UnloadAfterInterpreter == unloaded => (finalized \/ ~initialized) /\ objects={} /\ debt={}
NoCleanDebt == disposition="clean" => joined=created /\ objects={} /\ debt={} /\ ~loaded
RetainFailedImage == disposition="failed" => loaded /\ ~unloaded /\ ~finalized
====
