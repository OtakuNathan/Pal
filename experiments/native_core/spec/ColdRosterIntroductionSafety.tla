---- MODULE ColdRosterIntroductionSafety ----
EXTENDS Naturals, FiniteSets
\* Guard abstraction for the explicit installed bootstrap's cold passive
\* module introduction. The generated dialogue/manifest storage lifecycle
\* remains unchanged; this model does not confer operation authority.
Target == {"memory","checklist","execution"}
Prior == {{"memory"},{"memory","checklist"}}
WithExecution == {{"memory","execution"},Target}
Unknown == {"memory","foreign"}
Sources == Prior \cup WithExecution \cup {Unknown}
VARIABLES source,digest,authenticated,trusted,validExisting,priorClock,
          candidate,clock,accepted,prepared,ordinary,durable,durableClock,saved,last,repairRequired,repaired
vars == <<source,digest,authenticated,trusted,validExisting,priorClock,
          candidate,clock,accepted,prepared,ordinary,durable,durableClock,saved,last,repairRequired,repaired>>
Init ==
  /\ source \in Sources /\ digest \in Sources
  /\ authenticated \in BOOLEAN /\ trusted \in BOOLEAN /\ validExisting \in BOOLEAN
  /\ priorClock \in (IF "execution" \in source THEN {0,1} ELSE {0})
  /\ candidate={} /\ clock=0 /\ accepted=FALSE /\ prepared=FALSE /\ ordinary=0
  /\ repairRequired \in BOOLEAN /\ repaired=FALSE
  /\ durable=source /\ durableClock=priorClock /\ saved=FALSE /\ last="init"
KnownAdmission ==
  /\ authenticated /\ digest=source
  /\ ((source \in WithExecution /\ validExisting) \/ (source \in Prior /\ trusted))
Prepare ==
  /\ ~prepared
  /\ prepared'=TRUE /\ accepted'=KnownAdmission
  /\ candidate'=(IF accepted' THEN Target ELSE {})
  /\ clock'=(IF accepted' /\ "execution" \in source THEN priorClock ELSE 0)
  /\ last'="prepare"
  /\ UNCHANGED <<source,digest,authenticated,trusted,validExisting,priorClock,ordinary,durable,durableClock,saved,repairRequired,repaired>>
HumanInput ==
  /\ accepted /\ ~saved /\ ~repairRequired /\ ordinary<1 /\ ordinary'=ordinary+1 /\ clock'=clock+1 /\ last'="human"
  /\ UNCHANGED <<source,digest,authenticated,trusted,validExisting,priorClock,candidate,accepted,prepared,durable,durableClock,saved,repairRequired,repaired>>
Repair ==
  /\ accepted /\ ~saved /\ repairRequired /\ ~repaired /\ ordinary=0
  /\ repaired'=TRUE /\ last'="repair"
  /\ UNCHANGED <<source,digest,authenticated,trusted,validExisting,priorClock,candidate,clock,accepted,prepared,ordinary,durable,durableClock,saved,repairRequired>>
Save ==
  /\ accepted /\ ~saved /\ (ordinary>0 \/ repaired)
  /\ durable'=candidate /\ durableClock'=clock /\ saved'=TRUE /\ last'="save"
  /\ UNCHANGED <<source,digest,authenticated,trusted,validExisting,priorClock,candidate,clock,accepted,prepared,ordinary,repairRequired,repaired>>
Next == Prepare \/ HumanInput \/ Repair \/ Save
Spec == Init /\ [][Next]_vars
ExactSource == accepted => authenticated /\ digest=source
TrustedIntroduction == accepted /\ "execution" \notin source => trusted /\ source \in Prior
ExistingPreserved == accepted /\ "execution" \in source => validExisting /\ clock=priorClock+ordinary
NoFabricatedHistory == accepted /\ "execution" \notin source => clock=ordinary
CompleteCandidate == accepted => candidate=Target
NoPrematureDurable == ~saved => durable=source /\ durableClock=priorClock
OnlyActualSave == saved => accepted /\ (ordinary>0 \/ repaired) /\ durable=Target /\ durableClock=clock
====
