---- MODULE TurnPublicationCAS ----
EXTENDS TurnPublication, Naturals
VARIABLES otherState, otherEvent, epoch, previous, previousOther

Other == INSTANCE TurnPublication WITH state <- otherState, event <- otherEvent

(* Two detached candidates prepared against version zero. A reentrant
   publication may win first; a stale candidate can still be discarded.
   Real payload identity, parsing and external guards are runtime checks. *)
CASInit ==
  /\ Init /\ Other!Init
  /\ epoch = 0
  /\ previous = state /\ previousOther = otherState

PublishA ==
  /\ Next /\ event' = "Publish"
  /\ epoch = 0
  /\ epoch' = epoch + 1
  /\ UNCHANGED <<otherState,otherEvent>>

PublishB ==
  /\ Other!Next /\ otherEvent' = "Publish"
  /\ epoch = 0
  /\ epoch' = epoch + 1
  /\ UNCHANGED <<state,event>>

DiscardA ==
  /\ Next /\ event' = "Discard"
  /\ UNCHANGED <<otherState,otherEvent,epoch>>

DiscardB ==
  /\ Other!Next /\ otherEvent' = "Discard"
  /\ UNCHANGED <<state,event,epoch>>

CASNext ==
  /\ (PublishA \/ PublishB \/ DiscardA \/ DiscardB)
  /\ previous' = state /\ previousOther' = otherState

CASSpec ==
  CASInit /\ [][CASNext]_<<state,event,otherState,otherEvent,epoch,previous,previousOther>>

NoStalePublish == epoch <= 1
PublishedCount == epoch = (IF state = "Published" THEN 1 ELSE 0) + (IF otherState = "Published" THEN 1 ELSE 0)
TerminalImmutable ==
  /\ (previous \in AllowedTerminals => previous = state)
  /\ (previousOther \in Other!AllowedTerminals => previousOther = otherState)
====
