---- MODULE ReviewCardAuthoritySafety ----
EXTENDS LocalResidentTextPhase, Naturals

\* The generated local lifecycle remains the only phase authority.
\* A card is a bounded presentation binding, not durable business state.
Scopes == 1..2
Revisions == 0..3
VARIABLES cardScope, cardRev, revision, selectedScope, tokenExact, inputExact, selectedRev, priorRev, applied
vars == <<state,event,cardScope,cardRev,revision,selectedScope,tokenExact,inputExact,selectedRev,priorRev,applied>>
CardInit ==
  /\ Init /\ cardScope=0 /\ cardRev=0 /\ revision=0 /\ selectedScope=0
  /\ tokenExact=FALSE /\ inputExact=FALSE /\ selectedRev=0 /\ priorRev=0 /\ applied=FALSE
Start ==
  /\ Next /\ event'="Start"
  /\ UNCHANGED <<cardScope,cardRev,revision,selectedScope,tokenExact,inputExact,selectedRev,priorRev,applied>>
Publish ==
  /\ state="Serving"
  /\ cardScope' \in Scopes /\ cardRev'=revision
  /\ applied'=FALSE
  /\ UNCHANGED <<state,event,revision,selectedScope,tokenExact,inputExact,selectedRev,priorRev>>
\* An independent durable revision may advance outside this presentation.
Advance ==
  /\ state="Serving" /\ revision<3 /\ revision'=revision+1
  /\ applied'=FALSE
  /\ UNCHANGED <<state,event,cardScope,cardRev,selectedScope,tokenExact,inputExact,selectedRev,priorRev>>
Select ==
  /\ state="Serving" /\ cardScope#0 /\ revision<3
  /\ selectedScope' \in Scopes /\ selectedScope'=cardScope
  /\ tokenExact' \in BOOLEAN /\ tokenExact'
  /\ inputExact' \in BOOLEAN /\ inputExact'
  /\ selectedRev'=cardRev /\ priorRev'=revision /\ cardRev=revision
  /\ revision'=revision+1 /\ applied'=TRUE
  /\ UNCHANGED <<state,event,cardScope,cardRev>>
Lifecycle ==
  /\ Next /\ event' \in {"Stop","Close","Joined"}
  /\ cardScope'=IF event'="Joined" THEN 0 ELSE cardScope
  /\ applied'=FALSE
  /\ UNCHANGED <<cardRev,revision,selectedScope,tokenExact,inputExact,selectedRev,priorRev>>
CardNext == Start \/ Publish \/ Advance \/ Select \/ Lifecycle
CardSpec == CardInit /\ [][CardNext]_vars
ExactScope == applied => selectedScope=cardScope /\ cardScope#0
ExactSelection == applied => tokenExact /\ inputExact
ExactRevision == applied => selectedRev=priorRev /\ revision=priorRev+1
RetiredCards == state="Closed" => cardScope=0
====
