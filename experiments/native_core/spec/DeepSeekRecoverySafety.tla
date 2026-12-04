---- MODULE DeepSeekRecoverySafety ----
EXTENDS DeepSeekRecoveryPhase, Integers
\* The model accepts a hidden fragment only after the raw replay's endpoint
\* and safe semantic projection match, and an explicit continuation separates
\* the fragments. The machine's terminal is request proof, not IO authority.
VARIABLES fragments, instructions, allExact, allSafe
vars == <<state,event,fragments,instructions,allExact,allSafe>>
SafetyInit ==
  /\ Init /\ fragments=0 /\ instructions=0 /\ allExact=TRUE /\ allSafe=TRUE
OrdinaryMessage ==
  /\ Next /\ event'="OrdinaryMessage"
  /\ UNCHANGED <<fragments,instructions,allExact,allSafe>>
RecoveryFragment ==
  /\ Next /\ event'="RecoveryFragment" /\ fragments<3
  /\ \E exact, safe \in BOOLEAN:
      /\ exact /\ safe
      /\ allExact'=(allExact /\ exact)
      /\ allSafe'=(allSafe /\ safe)
  /\ fragments'=fragments+1 /\ UNCHANGED instructions
Continuation ==
  /\ Next /\ event'="Continuation"
  /\ instructions'=IF state="AwaitingInstruction" THEN instructions+1 ELSE instructions
  /\ UNCHANGED <<fragments,allExact,allSafe>>
Seal ==
  /\ Next /\ event'="Seal"
  /\ UNCHANGED <<fragments,instructions,allExact,allSafe>>
SafetyNext == OrdinaryMessage \/ RecoveryFragment \/ Continuation \/ Seal
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactEndpoint == allExact
ExactSemantics == allSafe
InstructionsMatch == IF state="AwaitingInstruction" THEN fragments=instructions+1 ELSE fragments=instructions
SealedComplete == state="Sealed" => fragments=instructions
====
