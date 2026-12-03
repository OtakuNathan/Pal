---- MODULE ToolHintPublicationSafety ----
EXTENDS TurnPublication, Naturals, FiniteSets
Records == 1..3
EpochLimit == 3

VARIABLES epoch, baseEpoch, retained, resultOk, candidateHint, delivered,
          priorRetained, publishedEpoch, last
vars == <<state,event,epoch,baseEpoch,retained,resultOk,candidateHint,delivered,
          priorRetained,publishedEpoch,last>>

\* Every ticket captures the currently published successful invocations
\* of its one exact paired alias. The payload guard is separate from the
\* generated publication relation.
HintInit ==
  /\ Init
  /\ epoch=0 /\ baseEpoch=0 /\ retained \in SUBSET Records
  /\ resultOk \in BOOLEAN
  /\ candidateHint=(resultOk /\ retained={})
  /\ priorRetained=retained /\ delivered=FALSE /\ publishedEpoch=0 /\ last="prepare"

Publish ==
  /\ Next /\ event'="Publish"
  /\ epoch=baseEpoch
  /\ epoch<EpochLimit
  /\ IF resultOk THEN \E r \in Records \ retained : retained'=retained \cup {r}
                   ELSE retained'=retained
  /\ priorRetained'=retained /\ publishedEpoch'=epoch
  /\ epoch'=epoch+1 /\ delivered'=candidateHint /\ last'="publish"
  /\ UNCHANGED <<baseEpoch,resultOk,candidateHint>>

Discard ==
  /\ Next /\ event'="Discard"
  /\ priorRetained'=retained /\ last'="discard"
  /\ UNCHANGED <<epoch,baseEpoch,retained,resultOk,candidateHint,delivered,publishedEpoch>>

\* A retired retained success (rollback/compact) is an independently
\* published change and invalidates any candidate prepared from its epoch.
Retire ==
  /\ epoch<EpochLimit
  /\ \E r \in retained : retained'=retained \ {r}
  /\ epoch'=epoch+1 /\ priorRetained'=retained /\ last'="retire"
  /\ UNCHANGED <<state,event,baseEpoch,resultOk,candidateHint,delivered,publishedEpoch>>

\* This creates a new ticket in its generated initial state, not a
\* transition reopening the preceding terminal ticket.
FreshTicket ==
  /\ state \in AllowedTerminals
  /\ state'="Prepared" /\ event'="NONE"
  /\ baseEpoch'=epoch /\ resultOk' \in BOOLEAN
  /\ candidateHint'=(resultOk' /\ retained={})
  /\ priorRetained'=retained /\ last'="prepare"
  /\ UNCHANGED <<epoch,retained,delivered,publishedEpoch>>

HintNext == Publish \/ Discard \/ Retire \/ FreshTicket
HintSpec == HintInit /\ [][HintNext]_vars

HintExact == last="publish" => delivered=(resultOk /\ priorRetained={})
NoStalePublication == last="publish" => publishedEpoch=baseEpoch
NoEarlyConsumption == last \in {"prepare","discard"} => retained=priorRetained
====
