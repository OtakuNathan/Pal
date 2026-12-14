---- MODULE TaskNoticeSafety ----
EXTENDS LocalResidentTextPhase, Naturals

\* One outstanding FF loan or physical delivery. A write has zero, partial
\* or full extent. Even a full write may lack a successful completion.
\* 3 denotes unknown physical extent, including provider receipt loss.
VARIABLES queued, overlap, job, pending, receipt, extent, success, disposition, lateAdmission, premature
payload == <<job, pending, receipt, extent, success, disposition, lateAdmission, premature>>
Idle == job = "none" /\ pending = 0
NoticeInit == Init /\ queued = FALSE /\ overlap = FALSE /\ Idle /\ receipt = 0 /\ extent = 0 /\ success = FALSE
              /\ disposition = "none" /\ lateAdmission = FALSE /\ premature = FALSE

Reset(j, d) ==
  /\ job' = j /\ pending' = 0 /\ receipt' = 0 /\ extent' = 0
  /\ success' = FALSE /\ disposition' = d /\ lateAdmission' = FALSE /\ premature' = FALSE

PhaseMove ==
  /\ Next
  /\ (event' = "Close" => Idle)
  /\ UNCHANGED <<payload, overlap>>
  /\ queued' = (queued /\ state' = "Serving")

Read ==
  /\ state = "Serving" /\ Idle
  /\ Reset("read", "none")

JoinRead ==
  /\ job = "read"
  /\ \/ Reset("none", "none")
     \/ Reset("settle", "refused")
     \/ /\ state = "Serving"
        /\ pending' \in 1..2
        /\ job' = "none"
        /\ lateAdmission' = (state # "Serving")
        /\ UNCHANGED <<receipt, extent, success, disposition, premature>>

\* The review service joins before a task memory card may acquire a ticket.
\* While it holds the loan, neither selection dispatch nor close is legal.
Stage ==
  /\ state = "Serving"
  /\ (job = "read" \/ (job = "settle" /\ disposition = "accepted"))
  /\ Reset("stage", "none")

JoinStage ==
  /\ job = "stage"
  /\ \/ Reset("settle", "refused")
     \/ /\ state = "Serving" /\ job' = "none"
        /\ pending' \in 1..2
        /\ lateAdmission' = (state # "Serving")
        /\ UNCHANGED <<receipt, extent, success, disposition, premature>>

Written ==
  /\ pending # 0 /\ job = "none"
  /\ receipt' \in 1..2 /\ receipt' = pending
  /\ extent' \in 0..3 /\ success' \in BOOLEAN
  /\ success' => extent' = 2
  /\ disposition' = IF success' THEN "accepted" ELSE
                       IF extent' # 0 THEN "uncertain" ELSE "refused"
  /\ job' = "settle" /\ UNCHANGED pending
  /\ UNCHANGED <<lateAdmission, premature>>

JoinSettlement ==
  /\ job = "settle"
  /\ job' = "none"
  /\ pending' = 0
  /\ receipt' = 0
  /\ UNCHANGED <<extent, success, disposition, lateAdmission, premature>>

\* A joined part ACK can supply the next packet directly to the loop.
\* Only the next packet has a new physical ticket. Stop refuses it.
Continue ==
  /\ job = "settle"
  /\ state = "Serving"
  /\ \E confirmed \in BOOLEAN:
       /\ confirmed /\ disposition = "accepted"
       /\ premature' = (~confirmed \/ disposition # "accepted")
  /\ pending' \in 1..2 /\ pending' # pending
  /\ job' = "none" /\ receipt' = 0 /\ extent' = 0
  /\ success' = FALSE /\ disposition' = "none"
  /\ lateAdmission' = (state # "Serving")

\* A selection can arrive while a notification is in flight, but waits
\* for the same FF owner. Stop drops unstarted work and joins active work.
Select ==
  /\ state = "Serving" /\ ~queued /\ job # "select"
  /\ queued' = TRUE /\ UNCHANGED <<payload, overlap>>

Dispatch ==
  /\ state = "Serving" /\ queued /\ Idle
  /\ queued' = FALSE /\ overlap' = ~Idle
  /\ Reset("select", "none")

JoinSelection ==
  /\ job = "select" /\ Reset("none", "none")

NoticeNext ==
  \/ PhaseMove
  \/ /\ UNCHANGED <<state, event>>
     /\ \/ Select \/ Dispatch
        \/ /\ UNCHANGED <<queued, overlap>>
           /\ ((Read /\ ~queued) \/ JoinRead \/ Stage \/ JoinStage \/ Written \/ JoinSettlement \/ Continue \/ JoinSelection)
NoticeSpec == NoticeInit /\ [][NoticeNext]_<<state, event, payload, queued, overlap>>
OneEventOwner == ~overlap /\ (queued => state = "Serving")
ExactNoticeRoute == receipt = 0 \/ receipt = pending
NoPartialAck == /\ (disposition = "accepted" => success /\ extent = 2)
                /\ (~success /\ extent > 0 => disposition = "uncertain")
NoNoticeDebtAtClose == state \in {"Closing", "Closed"} => Idle
NoUnconfirmedContinuation == ~premature
NoNewNoticeAfterStop == ~lateAdmission
====
