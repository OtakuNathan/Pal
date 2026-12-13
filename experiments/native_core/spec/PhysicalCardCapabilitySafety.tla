---- MODULE PhysicalCardCapabilitySafety ----
EXTENDS LocalResidentTextPhase

\* A mounted physical port explicitly opts into detached cards; integer
\* legacy mount receipts imply false. The generated phase owns teardown.
VARIABLES capable, detachedCard, accepted, eventInteraction, selection
vars == <<state,event,capable,detachedCard,accepted,eventInteraction,selection>>
CardInit ==
  /\ Init /\ capable \in BOOLEAN /\ detachedCard=FALSE
  /\ accepted=FALSE /\ eventInteraction=FALSE /\ selection=FALSE
Start ==
  /\ Next /\ event'="Start"
  /\ UNCHANGED <<capable,detachedCard,accepted,eventInteraction,selection>>
Present ==
  /\ state="Serving" /\ capable
  /\ detachedCard'=TRUE
  /\ UNCHANGED <<state,event,capable,accepted,eventInteraction,selection>>
Offer ==
  /\ state="Serving"
  /\ eventInteraction' \in BOOLEAN /\ selection' \in BOOLEAN
  /\ accepted'=(IF selection' THEN capable /\ eventInteraction' ELSE ~eventInteraction')
  /\ UNCHANGED <<state,event,capable,detachedCard>>
Lifecycle ==
  /\ Next /\ event' \in {"Stop","Close","Joined"}
  /\ detachedCard'=FALSE /\ accepted'=FALSE
  /\ UNCHANGED <<capable,eventInteraction,selection>>
CardNext == Start \/ Present \/ Offer \/ Lifecycle
CardSpec == CardInit /\ [][CardNext]_vars
CapabilityExact == detachedCard => capable
SelectionCapability == accepted /\ selection => capable
EventClassExact == accepted => eventInteraction=selection
NoPresentationAfterClose == state="Closed" => ~detachedCard /\ ~accepted
====
