---- MODULE PackageSwitchSafety ----
EXTENDS PackageSwitchPhase, Naturals
VARIABLES withdrawn, installed, started, live, confirmed, failed,
          receipt, accepted, previous
facts == <<state,event,withdrawn,installed,started,live,confirmed,failed>>
vars == <<facts,receipt,accepted,previous>>
SafetyInit ==
  /\ Init /\ withdrawn=FALSE /\ installed=FALSE /\ started=FALSE
  /\ live=FALSE /\ confirmed=FALSE /\ failed=FALSE
  /\ receipt="current" /\ accepted=FALSE /\ previous=facts
Valid ==
  /\ Next
  /\ withdrawn'=(withdrawn \/ (state="Withdraw" /\ event'="Ok"))
  /\ installed'=CASE state="Publish" -> event' # "Fail"
                 [] state="Revert" -> event'="Fail"
                 [] OTHER -> installed
  \* A failed start can leave a partially running generation.
  /\ started'=((started \/ state="Activate") /\ ~(state="Cleanup" /\ event'="Ok"))
  /\ live'=(live \/ (state="Activate" /\ event'="Ok"))
  /\ confirmed'=(state="Record" /\ event'="Ok")
  /\ failed'=(failed \/ event' # "Ok")
SafetyNext ==
  /\ previous'=facts /\ receipt' \in {"current","foreign","duplicate"}
  /\ ( \/ /\ accepted'=TRUE /\ receipt'="current" /\ Valid
       \/ /\ accepted'=FALSE /\ UNCHANGED facts )
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactReceipt == accepted => receipt="current"
RefusalPreserves == ~accepted => facts=previous
WithdrawFirst == state="Publish" \/ installed => withdrawn
CleanupFirst == state="Revert" => ~started /\ installed
RestorePrevious == state="Restore" => ~installed /\ ~started
KeepFiles == started \/ state="Activate" => installed
LiveUntilRecorded == live => started /\ installed /\ state \in {"Record","Done"}
Confirmed == confirmed => state="Done" /\ live /\ ~failed
Terminal == state="Done" => failed \/ confirmed
====
