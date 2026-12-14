---- MODULE ResidentSnapshotTransactionSafety ----
EXTENDS ResidentSnapshotTransaction, Naturals
VARIABLES n, mode, pos, pending, nextTicket, captured, prepared, installed, finished, resetAttempted, failures, last, joined
Active == {"Capture","Prepare","Install","Finish","Reset"}
vars == <<state,event,n,mode,pos,pending,nextTicket,captured,prepared,installed,finished,resetAttempted,failures,last,joined>>
SafetyInit ==
  /\ Init /\ n \in 0..3 /\ mode="none" /\ pos=0 /\ pending=0 /\ nextTicket=1
  /\ captured=0 /\ prepared=0 /\ installed=0 /\ finished=0 /\ resetAttempted=0 /\ failures=0
  /\ last="init" /\ joined=0
Start ==
  /\ state="New" /\ Next
  /\ event' \in {"StartCapture","StartRestore","StartReset"}
  /\ mode'=CASE event'="StartCapture" -> "capture" [] event'="StartRestore" -> "restore" [] OTHER -> "reset"
  /\ UNCHANGED <<n,pos,pending,nextTicket,captured,prepared,installed,finished,resetAttempted,failures,last,joined>>
Issue ==
  /\ state \in Active /\ pos<n /\ pending=0
  /\ pending'=nextTicket /\ nextTicket'=nextTicket+1 /\ last'="issue"
  /\ UNCHANGED <<state,event,n,mode,pos,captured,prepared,installed,finished,resetAttempted,failures,joined>>
Receipt ==
  /\ pending#0
  /\ \E claim \in 1..9:
       /\ claim=pending /\ joined'=claim
  /\ pending'=0 /\ pos'=pos+1 /\ last'="receipt"
  /\ captured'=captured+IF state="Capture" THEN 1 ELSE 0
  /\ prepared'=prepared+IF state="Prepare" THEN 1 ELSE 0
  /\ installed'=installed+IF state="Install" THEN 1 ELSE 0
  /\ finished'=finished+IF state="Finish" THEN 1 ELSE 0
  /\ resetAttempted'=resetAttempted+IF state="Reset" THEN 1 ELSE 0
  /\ IF state="Reset" THEN failures' \in {failures,failures+1} ELSE failures'=failures
  /\ UNCHANGED <<state,event,n,mode,nextTicket>>
Fail ==
  /\ pending#0 /\ Next /\ event'="Fail"
  /\ pending'=0 /\ last'="fail"
  /\ UNCHANGED <<n,mode,pos,nextTicket,captured,prepared,installed,finished,resetAttempted,failures,joined>>
Advance ==
  /\ state \in Active /\ pos=n /\ pending=0
  /\ Next /\ event'=IF state="Reset" /\ failures#0 THEN "Fail" ELSE "Advance"
  /\ pos'=0 /\ last'="advance"
  /\ UNCHANGED <<n,mode,pending,nextTicket,captured,prepared,installed,finished,resetAttempted,failures,joined>>
SafetyNext == Start \/ Issue \/ Receipt \/ Fail \/ Advance
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
Bounds == pos<=n /\ captured<=n /\ prepared<=n /\ installed<=n /\ finished<=n /\ resetAttempted<=n /\ failures<=resetAttempted
PrepareBeforeInstall == (state \in {"Install","Finish"} \/ (state="Done" /\ mode="restore")) => prepared=n
InstallBeforeFinish == (state="Finish" \/ (state="Done" /\ mode="restore")) => installed=n
CompleteRestore == (state="Done" /\ mode="restore") => finished=n
CompleteCapture == (state="Done" /\ mode="capture") => captured=n
CompleteReset == (state="Done" /\ mode="reset") => resetAttempted=n /\ failures=0
TerminalNoReceipt == state \in {"Done","Failed"} => pending=0
IssuedOnlyWhenAvailable == pending#0 => state \in Active /\ pos<n /\ pending=nextTicket-1
ExactJoin == last="receipt" => joined=nextTicket-1
====
