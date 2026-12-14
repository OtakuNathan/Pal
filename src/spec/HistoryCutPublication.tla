---- MODULE HistoryCutPublication ----
EXTENDS HistoryCutTxn

(* Two abstract versions suffice to check the reservation topology. Actual
   cut identity, monotonic counters and CAS predicates are C++ runtime
   guards. This model verifies accepted event ordering and publication,
   not the external physical L1 payload or Python callbacks. *)
VARIABLES reserved, published, proposed, previous, bad

PublicationInit ==
  /\ Init
  /\ reserved = FALSE
  /\ published = 0
  /\ proposed = 0
  /\ previous = 0
  /\ bad = FALSE

PublicationNext ==
  /\ Next
  /\ bad' = (bad \/ (event' = "Prepare" /\ reserved)
                 \/ (event' \in {"Publish", "Abort"} /\ ~reserved))
  /\ reserved' = (event' = "Prepare")
  /\ proposed' = IF event' = "Prepare" THEN IF published = 0 THEN 1 ELSE 0 ELSE proposed
  /\ published' = IF event' = "Publish" THEN proposed ELSE published
  /\ previous' = published

PublicationSpec ==
  PublicationInit /\ [][PublicationNext]_<<state,event,reserved,published,proposed,previous,bad>>

PublicationTypeOK ==
  TypeOK /\ reserved \in BOOLEAN /\ bad \in BOOLEAN
  /\ published \in {0,1} /\ proposed \in {0,1} /\ previous \in {0,1}

NoIllegalPublication == ~bad
SlotCoherent == reserved = (state = "Prepared")
OnlyPublishedChangeMoves == published # previous => event = "Publish"

====
