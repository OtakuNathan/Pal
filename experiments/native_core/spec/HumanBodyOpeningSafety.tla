---- MODULE HumanBodyOpeningSafety ----
EXTENDS TurnProgramPhase, Naturals
\* One trusted ordinary-human admission with an owning normalized body.
\* Payload validation/exposure facts are abstract; exact I/O is verified
\* separately against the actual History and model effects.
VARIABLES source, binding, validBody, requiresExposure, custody, moves, published, generated, last
vars == <<state,event,source,binding,validBody,requiresExposure,custody,moves,published,generated,last>>
ExactSource == source \in {"inline","typed"} /\ binding
AdmittedBody == validBody /\ ~requiresExposure
BodyInit ==
  /\ Init /\ source \in {"inline","typed","both","missing","legacy"}
  /\ binding \in BOOLEAN /\ validBody \in BOOLEAN /\ requiresExposure \in BOOLEAN
  /\ custody="resident" /\ moves=0 /\ published=FALSE /\ generated=FALSE /\ last="init"
Transfer ==
  /\ state="Open" /\ custody="resident" /\ ExactSource /\ moves<2
  /\ custody'="effect" /\ moves'=moves+1 /\ last'="transfer"
  /\ UNCHANGED <<state,event,published,generated>>
Publish ==
  /\ state="Open" /\ custody="effect" /\ AdmittedBody
  /\ Next /\ event'="Opened"
  /\ custody'="history" /\ published'=TRUE /\ last'="publish"
  /\ UNCHANGED <<moves,generated>>
Refuse ==
  /\ state="Open" /\ custody="effect"
  /\ Next /\ event'="Finish"
  /\ custody'="released" /\ last'="refuse"
  /\ UNCHANGED <<moves,published,generated>>
Advance ==
  /\ state \in {"Preflight","Generate","Accept","Seal","Reply"}
  /\ published /\ Next
  /\ event' \in {"GenerateReady","DraftReady","SealReady","ReplyReady","Finish"}
  /\ generated'=(generated \/ event'="GenerateReady") /\ last'="advance"
  /\ UNCHANGED <<custody,moves,published>>
Release ==
  /\ state="Close" /\ Next /\ event'="Release"
  /\ last'="release"
  /\ UNCHANGED <<custody,moves,published,generated>>
BodyNext ==
  /\ (Transfer \/ Publish \/ Refuse \/ Advance \/ Release)
  /\ UNCHANGED <<source,binding,validBody,requiresExposure>>
BodySpec == BodyInit /\ [][BodyNext]_vars
MovedOnlyExact == moves>0 => ExactSource
SingleMove == moves<=1
PublishedValid == published => validBody /\ ~requiresExposure /\ ExactSource
HistoryCustody == published <=> custody="history"
PreflightHasRecord == state \in {"Preflight","Generate","Accept","Seal","Reply"} => published
GenerationHasRecord == generated => published
RefusedNeverPublished == custody="released" => ~published /\ ~generated
====
