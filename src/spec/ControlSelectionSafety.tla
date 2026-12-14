---- MODULE ControlSelectionSafety ----
EXTENDS TurnPublication, Naturals, FiniteSets

EpochLimit == 2
TokenLimit == 3
Counts == 0..2
VARIABLES epoch, settledEpoch, closedCount, active, scoped, handoff, unbound,
          selected, asked, admitted, last
vars == <<state,event,epoch,settledEpoch,closedCount,active,scoped,handoff,unbound,
          selected,asked,admitted,last>>

ControlInit ==
  /\ Init
  /\ epoch=0 /\ settledEpoch=0 /\ closedCount=0
  /\ active=FALSE /\ scoped=FALSE /\ handoff=FALSE /\ unbound=FALSE
  /\ selected=[token |-> 0, epoch |-> 0, count |-> 0, exact |-> FALSE,
                filtered |-> FALSE, handoff |-> FALSE, unbound |-> FALSE]
  /\ asked=0 /\ admitted=FALSE /\ last="init"

\* Active updates can leave the closed-record selection epoch unchanged.
PublishActive ==
  /\ Next /\ event'="Publish" /\ epoch<EpochLimit
  /\ epoch'=epoch+1 /\ active' \in BOOLEAN /\ last'="active"
  /\ UNCHANGED <<settledEpoch,closedCount,scoped,handoff,unbound,selected,asked,admitted>>

PublishClosed ==
  /\ Next /\ event'="Publish" /\ epoch<EpochLimit
  /\ epoch'=epoch+1 /\ settledEpoch'=epoch'
  /\ closedCount' \in Counts /\ active' \in BOOLEAN
  /\ scoped' \in BOOLEAN /\ handoff' \in BOOLEAN /\ unbound' \in BOOLEAN
  /\ closedCount'=0 => ~(scoped' \/ handoff' \/ unbound')
  /\ last'="closed"
  /\ UNCHANGED <<selected,asked,admitted>>

Discard ==
  /\ Next /\ event'="Discard" /\ last'="discard"
  /\ UNCHANGED <<epoch,settledEpoch,closedCount,active,scoped,handoff,unbound,selected,asked,admitted>>

FreshTicket ==
  /\ state \in AllowedTerminals
  /\ state'="Prepared" /\ event'="NONE" /\ last'="ticket"
  /\ UNCHANGED <<epoch,settledEpoch,closedCount,active,scoped,handoff,unbound,selected,asked,admitted>>

\* This is an immutable derived selection, not a new publication machine.
Select ==
  /\ selected.token<TokenLimit
  /\ \E filter \in BOOLEAN, count \in 0..closedCount :
       /\ ~filter => count=closedCount
       /\ selected'=[token |-> selected.token+1, epoch |-> settledEpoch,
                      count |-> count, exact |-> ~scoped, filtered |-> filter,
                      handoff |-> handoff, unbound |-> unbound]
  /\ last'="select"
  /\ UNCHANGED <<state,event,epoch,settledEpoch,closedCount,active,scoped,handoff,unbound,asked,admitted>>

Read ==
  /\ asked' \in 0..TokenLimit
  /\ admitted'=(asked'#0 /\ asked'=selected.token
                  /\ selected.epoch=settledEpoch
                  /\ ~selected.filtered
                  /\ selected.exact
                  /\ selected.count=closedCount+(IF active THEN 1 ELSE 0))
  /\ last'="read"
  /\ UNCHANGED <<state,event,epoch,settledEpoch,closedCount,active,scoped,handoff,unbound,selected>>

ControlNext == PublishActive \/ PublishClosed \/ Discard \/ FreshTicket \/ Select \/ Read
ControlSpec == ControlInit /\ [][ControlNext]_vars

ReadAccepted == last="read" /\ admitted
NoActiveOmission == ReadAccepted => ~active
NoScopedOmission == ReadAccepted => ~scoped
ExactEpoch == ReadAccepted => selected.epoch=settledEpoch
ExactToken == ReadAccepted => asked#0 /\ asked=selected.token
Unfiltered == ReadAccepted => ~selected.filtered
ExactFacts == ReadAccepted => selected.handoff=handoff /\ selected.unbound=unbound
====
