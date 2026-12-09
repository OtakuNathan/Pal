---- MODULE ReviewHumanIngressSafety ----
EXTENDS LocalResidentTextPhase
\* Local transport phase is generated; these facts describe only the
\* review work receipt, durable owner admission and host lease guard.
VARIABLES active, current, human, owner, changed, authorized, reconciled, joined, rootHeld
vars == <<state,event,active,current,human,owner,changed,authorized,reconciled,joined,rootHeld>>
ReviewInit ==
  /\ Init /\ active=FALSE /\ current=FALSE /\ human=FALSE /\ owner=FALSE
  /\ changed=FALSE /\ authorized=FALSE /\ reconciled=FALSE /\ joined=FALSE /\ rootHeld=TRUE
Start ==
  /\ Next /\ event'="Start"
  /\ UNCHANGED <<active,current,human,owner,changed,authorized,reconciled,joined,rootHeld>>
Ingress ==
  /\ state="Serving" /\ ~active /\ ~joined
  /\ current' \in BOOLEAN /\ human' \in BOOLEAN /\ owner' \in BOOLEAN
  /\ authorized' \in BOOLEAN /\ active'=(current' /\ human')
  /\ changed'=FALSE /\ reconciled'=FALSE
  /\ UNCHANGED <<state,event,joined,rootHeld>>
Resume ==
  /\ active /\ owner /\ ~authorized
  /\ changed'=TRUE
  /\ UNCHANGED <<state,event,active,current,human,owner,authorized,reconciled,joined,rootHeld>>
Receipt ==
  /\ active /\ active'=FALSE
  /\ UNCHANGED <<state,event,current,human,owner,changed,authorized,reconciled,joined,rootHeld>>
ChannelClose ==
  /\ Next /\ event' \in {"Stop","Close","Joined"}
  /\ UNCHANGED <<active,current,human,owner,changed,authorized,reconciled,joined,rootHeld>>
HostJoin ==
  /\ state="Closed" /\ ~active /\ ~joined
  /\ joined'=TRUE /\ rootHeld'=FALSE
  /\ UNCHANGED <<state,event,active,current,human,owner,changed,authorized,reconciled>>
ReviewNext == Start \/ Ingress \/ Resume \/ Receipt \/ ChannelClose \/ HostJoin
ReviewSpec == ReviewInit /\ [][ReviewNext]_vars
HumanAuthority == active => current /\ human
ResumeOwner == changed => current /\ human /\ owner /\ ~authorized
NoUnboundReceipt == ~reconciled
JoinAfterReceipt == active => rootHeld /\ ~joined
====
