---- MODULE TaskNoticeSafety ----
EXTENDS LocalResidentTextPhase, Naturals

\* One outstanding FF loan or physical delivery. A write has zero, partial
\* or full extent. Even a full write may lack a successful completion.
\* 3 denotes unknown physical extent, including provider receipt loss.
VARIABLES job, pending, receipt, extent, success, disposition, lateAdmission
payload == <<job, pending, receipt, extent, success, disposition, lateAdmission>>
Idle == job = "none" /\ pending = 0
NoticeInit == Init /\ Idle /\ receipt = 0 /\ extent = 0 /\ success = FALSE
              /\ disposition = "none" /\ lateAdmission = FALSE

Reset(j, d) ==
  /\ job' = j /\ pending' = 0 /\ receipt' = 0 /\ extent' = 0
  /\ success' = FALSE /\ disposition' = d /\ lateAdmission' = FALSE

PhaseMove ==
  /\ Next
  /\ (event' = "Close" => Idle)
  /\ UNCHANGED payload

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
        /\ UNCHANGED <<receipt, extent, success, disposition>>

Written ==
  /\ pending # 0 /\ job = "none"
  /\ receipt' \in 1..2 /\ receipt' = pending
  /\ extent' \in 0..3 /\ success' \in BOOLEAN
  /\ success' => extent' = 2
  /\ disposition' = IF success' THEN "accepted" ELSE
                       IF extent' # 0 THEN "uncertain" ELSE "refused"
  /\ job' = "settle" /\ UNCHANGED pending
  /\ UNCHANGED lateAdmission

JoinSettlement ==
  /\ job = "settle"
  /\ job' = "none"
  /\ pending' = 0
  /\ receipt' = 0
  /\ UNCHANGED <<extent, success, disposition, lateAdmission>>

NoticeNext ==
  \/ PhaseMove
  \/ /\ UNCHANGED <<state, event>>
     /\ (Read \/ JoinRead \/ Written \/ JoinSettlement)
NoticeSpec == NoticeInit /\ [][NoticeNext]_<<state, event, payload>>
ExactNoticeRoute == receipt = 0 \/ receipt = pending
NoPartialAck == /\ (disposition = "accepted" => success /\ extent = 2)
                /\ (~success /\ extent > 0 => disposition = "uncertain")
NoNoticeDebtAtClose == state \in {"Closing", "Closed"} => Idle
NoNewNoticeAfterStop == ~lateAdmission
====
