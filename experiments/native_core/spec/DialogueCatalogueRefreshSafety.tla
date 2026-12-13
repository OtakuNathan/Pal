---- MODULE DialogueCatalogueRefreshSafety ----
EXTENDS DialoguePhase, Naturals
\* One resident control joins the existing model catalogue publication.
\* Booleans abstract the actual candidate compatibility/active/effort
\* and read-only settings guards; C++ tests exercise those payloads.
VARIABLES generation, sessionGeneration, before, settingsSame, evaluated,
          valid, keepsActive, keepsEffort, checked, receipt, published,
          effectSafe, joinedGuard, ready
vars == <<state,event,generation,sessionGeneration,before,settingsSame,
          evaluated,valid,keepsActive,keepsEffort,checked,receipt,published,
          effectSafe,joinedGuard,ready>>
SafetyInit ==
  /\ Init /\ generation=1 /\ sessionGeneration=1 /\ before=1
  /\ settingsSame=TRUE /\ evaluated=FALSE /\ valid=FALSE
  /\ keepsActive=FALSE /\ keepsEffort=FALSE /\ checked=FALSE
  /\ receipt=FALSE /\ published=FALSE /\ effectSafe=FALSE
  /\ joinedGuard=TRUE /\ ready=TRUE
Restore ==
  /\ Next /\ event' \in {"Restore","Restored"}
  /\ UNCHANGED <<generation,sessionGeneration,before,settingsSame,evaluated,
                 valid,keepsActive,keepsEffort,checked,receipt,published,effectSafe,joinedGuard,ready>>
Begin ==
  /\ ready /\ generation<3 /\ Next /\ event'="Control"
  /\ before'=generation /\ evaluated'=FALSE /\ valid'=FALSE
  /\ keepsActive'=FALSE /\ keepsEffort'=FALSE /\ checked'=FALSE
  /\ receipt'=FALSE /\ published'=FALSE /\ effectSafe'=FALSE
  /\ UNCHANGED <<generation,sessionGeneration,settingsSame,joinedGuard,ready>>
Evaluate ==
  /\ state="Controlling" /\ ~evaluated
  /\ evaluated'=TRUE /\ checked'=settingsSame
  /\ valid' \in BOOLEAN /\ keepsActive' \in BOOLEAN /\ keepsEffort' \in BOOLEAN
  /\ UNCHANGED <<state,event,generation,sessionGeneration,before,settingsSame,receipt,published,effectSafe,joinedGuard,ready>>
ExternalSettings ==
  /\ state="Controlling" /\ settingsSame'=~settingsSame
  /\ UNCHANGED <<state,event,generation,sessionGeneration,before,evaluated,valid,keepsActive,keepsEffort,checked,
                 receipt,published,effectSafe,joinedGuard,ready>>
Publish ==
  /\ state="Controlling" /\ evaluated /\ ~receipt
  /\ valid /\ keepsActive /\ keepsEffort /\ checked
  /\ generation'=generation+1 /\ receipt'=TRUE /\ published'=TRUE
  /\ effectSafe'=TRUE
  /\ UNCHANGED <<state,event,sessionGeneration,before,settingsSame,evaluated,valid,keepsActive,keepsEffort,checked,joinedGuard,ready>>
Refuse ==
  /\ state="Controlling" /\ evaluated /\ ~receipt
  /\ receipt'=TRUE /\ published'=FALSE /\ effectSafe' \in BOOLEAN
  /\ UNCHANGED <<state,event,generation,sessionGeneration,before,settingsSame,evaluated,valid,keepsActive,keepsEffort,checked,joinedGuard,ready>>
Join ==
  /\ state="Controlling" /\ receipt /\ Next /\ event'="Finish"
  /\ sessionGeneration'=generation
  /\ joinedGuard'=settingsSame /\ ready'=(settingsSame /\ (published \/ effectSafe))
  /\ UNCHANGED <<generation,before,settingsSame,evaluated,valid,keepsActive,keepsEffort,checked,receipt,published,effectSafe>>
Close ==
  /\ state="Ready" /\ Next /\ event'="Close"
  /\ UNCHANGED <<generation,sessionGeneration,before,settingsSame,evaluated,valid,keepsActive,keepsEffort,checked,receipt,published,effectSafe,joinedGuard,ready>>
SafetyNext == Restore \/ Begin \/ Evaluate \/ ExternalSettings \/ Publish \/ Refuse \/ Join \/ Close
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
PublicationAdmitted == published => valid /\ checked
PreservesActive == published => keepsActive
PreservesEffort == published => keepsEffort
RefusalKeepsGeneration == receipt /\ ~published => generation=before
GenerationJoined == state="Ready" => sessionGeneration=generation
ReadyAfterSettingsGuard == state="Ready" /\ receipt /\ ready => joinedGuard /\ (published \/ effectSafe)
====
