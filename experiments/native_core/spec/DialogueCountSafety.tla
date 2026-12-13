---- MODULE DialogueCountSafety ----
EXTENDS DialoguePhase, Naturals
\* The ordinary read-only count branch of the generated DialoguePhase.
\* A retained request observes one R revision. Physical result and join
\* are separate from its exact successful budget verdict.
VARIABLES revision, bound, physical, terminal, joined, good, verified, stopped, submitted
vars == <<state,event,revision,bound,physical,terminal,joined,good,verified,stopped,submitted>>
SafetyInit ==
  /\ Init /\ revision=1 /\ bound=0
  /\ physical=FALSE /\ terminal=FALSE /\ joined=FALSE /\ good=FALSE
  /\ verified=FALSE /\ stopped=FALSE /\ submitted=FALSE
Keep == UNCHANGED <<revision,bound,physical,terminal,joined,good,verified,stopped,submitted>>
Opening ==
  /\ Next /\ event' \in {"Restore","Restored","Begin","RecordOpened","SaveOpening","OpeningSaveJoined","PrepareRecord","Measure"}
  /\ Keep
Start ==
  /\ state="Preparing" /\ ~stopped
  /\ Next /\ event'="OpenCount"
  /\ bound'=revision /\ physical'=FALSE /\ terminal'=FALSE /\ joined'=FALSE /\ good'=FALSE /\ verified'=FALSE
  /\ UNCHANGED <<revision,stopped,submitted>>
OpenStream ==
  /\ state="CountOpening" /\ Next /\ event'="ObserveCount"
  /\ physical'=TRUE
  /\ UNCHANGED <<revision,bound,terminal,joined,good,verified,stopped,submitted>>
Activity ==
  /\ state="CountObserving" /\ ~terminal
  /\ Next /\ event'="ObserveCount" /\ Keep
Terminal ==
  /\ state="CountObserving" /\ ~terminal
  /\ terminal'=TRUE /\ good' \in BOOLEAN
  /\ UNCHANGED <<state,event,revision,bound,physical,joined,verified,stopped,submitted>>
BeginJoin ==
  /\ state="CountObserving" /\ terminal
  /\ Next /\ event'="JoinCount" /\ Keep
Joined ==
  /\ state="CountJoining" /\ terminal /\ ~joined
  /\ joined'=TRUE
  /\ UNCHANGED <<state,event,revision,bound,physical,terminal,good,verified,stopped,submitted>>
CompletePhysical ==
  /\ state="CountJoining" /\ joined
  /\ Next /\ event'="CountSettled"
  /\ verified'=good
  /\ UNCHANGED <<revision,bound,physical,terminal,joined,good,stopped,submitted>>
CompleteImmediate ==
  /\ state="CountOpening"
  /\ Next /\ event'="CountSettled"
  /\ terminal'=TRUE /\ joined'=TRUE /\ good' \in BOOLEAN /\ verified'=good'
  /\ UNCHANGED <<revision,bound,physical,stopped,submitted>>
Clarify ==
  /\ state \in {"Preparing","CountOpening","CountObserving","CountJoining","Prepared"} /\ revision<2 /\ ~stopped
  /\ revision'=revision+1
  /\ UNCHANGED <<state,event,bound,physical,terminal,joined,good,verified,stopped,submitted>>
Prepare ==
  /\ state="Preparing" /\ verified /\ bound=revision /\ ~stopped
  /\ Next /\ event'="Prepared" /\ Keep
Submit ==
  /\ state="Prepared" /\ bound=revision /\ ~stopped
  /\ Next /\ event'="Open" /\ submitted'=TRUE
  /\ UNCHANGED <<revision,bound,physical,terminal,joined,good,verified,stopped>>
Stop ==
  /\ ~stopped /\ ~submitted /\ stopped'=TRUE
  /\ UNCHANGED <<state,event,revision,bound,physical,terminal,joined,good,verified,submitted>>
Failure ==
  /\ Next /\ event' \in {"CloseRecord","Fault"} /\ Keep
SafetyNext == Opening \/ Start \/ OpenStream \/ Activity \/ Terminal \/ BeginJoin \/ Joined \/ CompletePhysical \/ CompleteImmediate \/ Clarify \/ Prepare \/ Submit \/ Stop \/ Failure
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
VerifiedAfterJoin == verified => terminal /\ joined /\ good
NoStaleSubmission == submitted => bound=revision
NoFailedSubmission == submitted => verified /\ good
NoStoppedSubmission == submitted => ~stopped
====
