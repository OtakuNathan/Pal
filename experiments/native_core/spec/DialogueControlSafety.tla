---- MODULE DialogueControlSafety ----
EXTENDS DialoguePhase, Naturals
\* Exact advice confirmation is a consumer guard. Actual setting effects
\* are abstracted into a CAS receipt; the host selection machine owns them.
VARIABLES next,pending,kind,ready,eligible,target,active,observed,permit,permitRevision,
          revision,authorization,claimed,priorPermit,priorActive,last
Limit == 5
vars == <<state,event,next,pending,kind,ready,eligible,target,active,observed,permit,permitRevision,
          revision,authorization,claimed,priorPermit,priorActive,last>>
SafetyInit ==
  /\ Init /\ next=1 /\ pending=0 /\ kind="none" /\ ready=FALSE
  /\ eligible=FALSE /\ target=0 /\ active=0 /\ observed=FALSE /\ permit=0 /\ permitRevision=0
  /\ revision=0 /\ authorization=FALSE /\ claimed=0 /\ priorPermit=0 /\ priorActive=0 /\ last="init"
Restore ==
  /\ Next /\ event' \in {"Restore","Restored"} /\ last'="restore"
  /\ UNCHANGED <<next,pending,kind,ready,eligible,target,active,observed,permit,permitRevision,revision,authorization,claimed>>
Arm ==
  /\ Next /\ event'="Control" /\ pending=0 /\ next<=Limit
  /\ pending'=next /\ next'=next+1 /\ ready'=FALSE
Advice ==
  /\ observed /\ Arm /\ kind'="advice" /\ eligible' \in BOOLEAN /\ target' \in 0..1
  /\ permit'=0 /\ authorization'=FALSE /\ last'="advice"
  /\ UNCHANGED <<active,observed,permitRevision,revision,claimed>>
Other ==
  /\ Arm /\ kind'="other" /\ permit'=0 /\ authorization'=FALSE /\ last'="other"
  /\ UNCHANGED <<eligible,target,active,observed,permitRevision,revision,claimed>>
Confirm ==
  /\ observed /\ permit#0
  /\ \E token \in 1..Limit:
       /\ token=permit /\ claimed'=token
  /\ Arm /\ kind'="confirm" /\ permit'=0 /\ authorization'=TRUE /\ last'="confirm"
  /\ UNCHANGED <<eligible,target,active,observed,permitRevision,revision>>
Complete ==
  /\ state="Controlling" /\ pending#0 /\ ~ready /\ ready'=TRUE /\ last'="complete"
  /\ UNCHANGED <<state,event,next,pending,kind,eligible,target,active,observed,permit,permitRevision,revision,authorization,claimed>>
Take ==
  /\ state="Controlling" /\ pending#0 /\ ready /\ Next /\ event'="Finish"
  /\ pending'=0 /\ ready'=FALSE /\ kind'="none" /\ UNCHANGED next
TakeAdvice ==
  /\ kind="advice" /\ Take
  /\ permit'=(IF eligible THEN pending ELSE 0) /\ permitRevision'=revision /\ last'="advice-finish"
  /\ UNCHANGED <<eligible,target,active,observed,revision,authorization,claimed>>
TakeOther ==
  /\ kind="other" /\ Take /\ observed'=TRUE /\ last'="other-finish"
  /\ UNCHANGED <<eligible,target,active,permit,permitRevision,revision,authorization,claimed>>
TakeConfirm ==
  /\ kind="confirm" /\ Take
  /\ \E cas \in BOOLEAN:
       /\ active' = IF cas THEN target ELSE active
       /\ observed'=cas
  /\ last'="confirm-finish"
  /\ UNCHANGED <<eligible,target,permit,permitRevision,revision,authorization,claimed>>
UserTurn ==
  /\ observed /\ revision<2 /\ Next /\ event'="Begin"
  /\ permit'=0 /\ revision'=revision+1 /\ last'="turn"
  /\ UNCHANGED <<next,pending,kind,ready,eligible,target,active,observed,permitRevision,authorization,claimed>>
TurnStep ==
  /\ Next /\ event'\in {"RecordOpened","SaveOpening","OpeningSaveJoined","OpeningSaveRefused","PrepareRecord"} /\ last'="turn-step"
  /\ UNCHANGED <<next,pending,kind,ready,eligible,target,active,observed,permit,permitRevision,revision,authorization,claimed>>
TurnFinish ==
  /\ state="Preparing" /\ Next /\ event'="Finish" /\ last'="turn-finish"
  /\ UNCHANGED <<next,pending,kind,ready,eligible,target,active,observed,permit,permitRevision,revision,authorization,claimed>>
CatalogueChange ==
  /\ state="Ready" /\ revision<2 /\ revision'=revision+1 /\ permit'=0 /\ observed'=FALSE /\ last'="catalogue"
  /\ UNCHANGED <<state,event,next,pending,kind,ready,eligible,target,active,permitRevision,authorization,claimed>>
Close ==
  /\ pending=0 /\ Next /\ event'="Close" /\ permit'=0 /\ last'="close"
  /\ UNCHANGED <<next,pending,kind,ready,eligible,target,active,observed,permitRevision,revision,authorization,claimed>>
SafetyNext ==
  /\ (Restore \/ Advice \/ Other \/ Confirm \/ Complete \/ TakeAdvice \/ TakeOther \/ TakeConfirm \/ UserTurn \/ TurnStep \/ TurnFinish \/ CatalogueChange \/ Close)
  /\ priorPermit'=permit /\ priorActive'=active
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactConfirmation == last="confirm" => priorPermit#0 /\ claimed=priorPermit
EligiblePermit == permit#0 => eligible
CurrentPermit == permit#0 => permitRevision=revision
OnlyConfirmedCommit == active#priorActive => last="confirm-finish" /\ authorization
NoAdviceWrite == last="advice-finish" => active=priorActive
====
