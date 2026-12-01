---- MODULE ModelRegistryReplacement ----
EXTENDS Naturals
VARIABLES registry, registryEvent, a, ae, b, be, active, selected, last
Reg == INSTANCE ModelRegistryPhase WITH state <- registry, event <- registryEvent
A == INSTANCE ModelGenerationPhase WITH state <- a, event <- ae
B == INSTANCE ModelGenerationPhase WITH state <- b, event <- be
vars == <<registry,registryEvent,a,ae,b,be,active,selected,last>>
Init ==
  /\ Reg!Init /\ A!Init /\ B!Init
  /\ active=0 /\ selected=0 /\ last="init"
PublishA ==
  /\ registry="Open" /\ active=0 /\ a="Candidate"
  /\ A!Next /\ ae'="Publish" /\ active'=1 /\ last'="publish"
  /\ UNCHANGED <<registry,registryEvent,b,be,selected>>
ReplaceB ==
  /\ registry="Open" /\ active=1 /\ a="Active" /\ b="Candidate"
  /\ A!Next /\ ae'="Retire"
  /\ B!Next /\ be'="Publish" /\ active'=2 /\ last'="replace"
  /\ UNCHANGED <<registry,registryEvent,selected>>
RetireA ==
  /\ registry="Open" /\ active=1 /\ A!Next /\ ae'="Retire"
  /\ active'=0 /\ last'="retire" /\ UNCHANGED <<registry,registryEvent,b,be,selected>>
RetireB ==
  /\ registry="Open" /\ active=2 /\ B!Next /\ be'="Retire"
  /\ active'=0 /\ last'="retire" /\ UNCHANGED <<registry,registryEvent,a,ae,selected>>
Bind ==
  /\ registry="Open" /\ active#0 /\ selected'=active /\ last'="bind"
  /\ UNCHANGED <<registry,registryEvent,a,ae,b,be,active>>
Shutdown ==
  /\ registry="Open" /\ Reg!Next /\ registryEvent'="Shutdown"
  /\ IF active=1 THEN A!Next /\ ae'="Retire" ELSE UNCHANGED <<a,ae>>
  /\ IF active=2 THEN B!Next /\ be'="Retire" ELSE UNCHANGED <<b,be>>
  /\ active'=0 /\ last'="shutdown" /\ UNCHANGED selected
Next == PublishA \/ ReplaceB \/ RetireA \/ RetireB \/ Bind \/ Shutdown
Spec == Init /\ [][Next]_vars
ExactActiveIndex == (active=1)=(a="Active") /\ (active=2)=(b="Active")
ExactBind == last="bind" => selected=active /\ active#0
NoDrainingPublication == registry#"Open" => active=0
====
