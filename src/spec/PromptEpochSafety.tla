---- MODULE PromptEpochSafety ----
EXTENDS Naturals
VARIABLES cs,ce,ts,te,gen,proposed,pins,revision,pending,
          observedGen,observedRev,observedPin,stable,priorPins,priorGen,priorRev,last
C == INSTANCE HistoryCutTxn WITH state <- cs, event <- ce
T == INSTANCE TurnPublication WITH state <- ts, event <- te
Epochs == 0..1
Bodies == 1..2
vars == <<cs,ce,ts,te,gen,proposed,pins,revision,pending,
          observedGen,observedRev,observedPin,stable,priorPins,priorGen,priorRev,last>>
SafetyInit ==
  /\ C!Init /\ T!Init /\ gen=0 /\ proposed=0 /\ revision=0 /\ pending=FALSE
  /\ pins=[e \in Epochs |-> 0] /\ priorPins=pins
  /\ observedGen=0 /\ observedRev=0 /\ observedPin=0 /\ stable=0
  /\ priorGen=0 /\ priorRev=0 /\ last="init"

CutPrepare ==
  /\ C!Next /\ ce'="Prepare"
  /\ proposed' \in {gen,1} /\ last'="cut-prepare"
  /\ UNCHANGED <<ts,te,gen,pins,revision,pending,observedGen,observedRev,observedPin,stable>>
CutPublish ==
  /\ C!Next /\ ce'="Publish" /\ gen'=proposed /\ last'="cut-publish"
  /\ UNCHANGED <<ts,te,proposed,pins,revision,pending,observedGen,observedRev,observedPin,stable>>
CutAbort ==
  /\ C!Next /\ ce'="Abort" /\ last'="cut-abort"
  /\ UNCHANGED <<ts,te,gen,proposed,pins,revision,pending,observedGen,observedRev,observedPin,stable>>

\* A new native table candidate starts its generated publication relation.
\* The cut may change between preparation and the final join.
PromptPrepare ==
  /\ ~pending /\ ts'="Prepared" /\ te'="NONE" /\ (T!Init)' /\ pending'=TRUE
  /\ observedGen'=gen /\ observedRev'=revision /\ observedPin'=pins[gen]
  /\ IF pins[gen]=0 THEN stable' \in Bodies ELSE stable'=pins[gen]
  /\ last'="prompt-prepare"
  /\ UNCHANGED <<cs,ce,gen,proposed,pins,revision>>
PromptPublish ==
  /\ pending /\ revision<2
  /\ observedGen=gen
  /\ observedRev=revision
  /\ observedPin=pins[gen]
  /\ T!Next /\ te'="Publish"
  /\ pins'=[pins EXCEPT ![gen]=stable]
  /\ revision'=revision+1 /\ pending'=FALSE /\ last'="prompt"
  /\ UNCHANGED <<cs,ce,gen,proposed,observedGen,observedRev,observedPin,stable>>
PromptAbort ==
  /\ pending /\ T!Next /\ te'="Discard" /\ pending'=FALSE /\ last'="prompt-abort"
  /\ UNCHANGED <<cs,ce,gen,proposed,pins,revision,observedGen,observedRev,observedPin,stable>>

\* Another table publication changes R's revision without thawing L.
ReviseR ==
  /\ revision<2 /\ revision'=revision+1 /\ last'="R"
  /\ UNCHANGED <<cs,ce,ts,te,gen,proposed,pins,pending,observedGen,observedRev,observedPin,stable>>

SafetyNext ==
  /\ (CutPrepare \/ CutPublish \/ CutAbort \/ PromptPrepare \/ PromptPublish \/ PromptAbort \/ ReviseR)
  /\ priorPins'=pins /\ priorGen'=gen /\ priorRev'=revision
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
NoStalePublish == last="prompt" => observedGen=gen /\ observedRev=priorRev /\ observedPin=priorPins[gen]
NoThaw == \A e \in Epochs: priorPins[e]#0 => pins[e]=priorPins[e]
OnlyPublishCreates == pins#priorPins => last="prompt"
GenerationCommitOnly == gen#priorGen => last="cut-publish"
====
