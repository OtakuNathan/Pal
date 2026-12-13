---- MODULE PackageJobSafety ----
EXTENDS PackageJobPhase, Naturals
\* One admitted job, one worker, one deadline, one optional notification.
\* Receipt identities are abstracted to current (1) and foreign (2).
VARIABLES bound, launched, joined, expired, saved, sent, acknowledged,
          outstanding, finished, receipt, accepted, previous
facts == <<state,event,launched,joined,expired,saved,sent,acknowledged,
           outstanding,finished>>
vars == <<facts,bound,receipt,accepted,previous>>
SafetyInit ==
  /\ Init /\ bound \in BOOLEAN
  /\ launched=0 /\ joined=0 /\ expired=FALSE /\ saved=FALSE
  /\ sent=0 /\ acknowledged=0 /\ outstanding=0 /\ finished=FALSE
  /\ receipt=1 /\ accepted=FALSE /\ previous=facts
Valid ==
  /\ Next
  /\ (state="Saving" /\ event' # "Fail" => (event'="Notify") = (expired /\ bound))
  /\ launched'=IF event'="Launch" THEN launched+1 ELSE launched
  /\ joined'=IF event'="Complete" THEN joined+1 ELSE joined
  /\ expired'=(expired \/ event'="Timeout")
  /\ saved'=(saved \/ (state="Saving" /\ event' # "Fail"))
  /\ sent'=IF event'="Notify" THEN sent+1 ELSE sent
  /\ acknowledged'=IF event'="Receipt" THEN acknowledged+1 ELSE acknowledged
  /\ outstanding'=CASE event' \in {"Open","Timeout","Receipt"} -> outstanding+1
                   [] event'="Complete" /\ state # "Handoff" -> outstanding+1
                   [] state="Joined" -> outstanding
                   [] state \in {"Opening","Handoff","Saving","Recording"} /\ event' # "Complete" -> outstanding-1
                   [] OTHER -> outstanding
  /\ finished'=(event'="Finish")
SafetyNext ==
  /\ UNCHANGED bound /\ previous'=facts /\ receipt' \in {1,2}
  /\ ( \/ /\ accepted'=TRUE /\ receipt'=1 /\ Valid
       \/ /\ accepted'=FALSE /\ UNCHANGED facts )
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactReceipt == accepted => receipt=1
RefusalPreserves == ~accepted => facts=previous
SingleWorker == launched \in 0..1 /\ joined \in 0..launched
SingleWrite == outstanding \in 0..1
JoinBeforeSave == saved => joined=1
NotifyAfterCommit == sent>0 => saved /\ expired /\ bound
NoticeOnce == sent \in 0..1 /\ acknowledged \in 0..sent
NoEarlyClose == state="Done" => outstanding=0 /\ joined=launched /\ acknowledged=sent
Confirmed == finished => saved /\ (bound /\ expired => acknowledged=1)
====
