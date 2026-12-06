---- MODULE FileMutationGuards ----
EXTENDS FileMutationPhase, Naturals
CONSTANTS EarlyReceipt, LoseApplied, StaleAdmission
VARIABLES revision, authorizedRevision, authorized, submitted, done,
          replaced, joined, retained, cancelled, live
vars == <<state,event,revision,authorizedRevision,authorized,submitted,done,
          replaced,joined,retained,cancelled,live>>
InitGuard == Init /\ revision=0 /\ authorizedRevision=0 /\ authorized=FALSE
  /\ submitted=FALSE /\ done=FALSE /\ replaced=FALSE /\ joined=FALSE /\ retained=FALSE /\ cancelled=FALSE /\ live=TRUE
Advance == Next
  /\ (CASE event'="Authorize" -> /\ live /\ authorized'=TRUE /\ authorizedRevision'=revision
                                  /\ UNCHANGED <<submitted,joined,retained>>
       [] event'="Admit" -> /\ authorized /\ live /\ ~cancelled
                              /\ (StaleAdmission \/ authorizedRevision=revision)
                              /\ UNCHANGED <<authorized,authorizedRevision,submitted,joined,retained>>
       [] event'="Join" -> /\ submitted /\ done /\ joined'=TRUE /\ retained'=(replaced /\ ~LoseApplied)
                             /\ UNCHANGED <<authorized,authorizedRevision,submitted>>
       [] event'="Publish" -> /\ replaced /\ joined /\ ~cancelled /\ live /\ authorizedRevision=revision
                                /\ UNCHANGED <<authorized,authorizedRevision,submitted,joined,retained>>
       [] event'="Fail" -> /\ (~submitted \/ joined \/ EarlyReceipt)
                             /\ UNCHANGED <<authorized,authorizedRevision,submitted,joined,retained>>
       [] OTHER -> UNCHANGED <<authorized,authorizedRevision,submitted,joined,retained>>)
  /\ UNCHANGED <<revision,done,replaced,cancelled,live>>
Submit == /\ state="Admitted" /\ ~submitted /\ ~cancelled /\ submitted'=TRUE
          /\ UNCHANGED <<state,event,revision,authorizedRevision,authorized,done,replaced,joined,retained,cancelled,live>>
Work == /\ submitted /\ ~done /\ done'=TRUE /\ replaced' \in BOOLEAN
        /\ UNCHANGED <<state,event,revision,authorizedRevision,authorized,submitted,joined,retained,cancelled,live>>
Cancel == /\ ~cancelled /\ cancelled'=TRUE
          /\ UNCHANGED <<state,event,revision,authorizedRevision,authorized,submitted,done,replaced,joined,retained,live>>
Change == /\ revision=0 /\ state \in {"Observed","Authorized","Planned"} /\ revision'=1
          /\ UNCHANGED <<state,event,authorizedRevision,authorized,submitted,done,replaced,joined,retained,cancelled,live>>
Retire == /\ live /\ state \notin {"Published","Refused"} /\ live'=FALSE
          /\ UNCHANGED <<state,event,revision,authorizedRevision,authorized,submitted,done,replaced,joined,retained,cancelled>>
NextGuard == Advance \/ Submit \/ Work \/ Cancel \/ Change \/ Retire
SpecGuard == InitGuard /\ [][NextGuard]_vars
JoinedReceipt == state \in {"Published","Refused"} /\ submitted => joined
KnownEffect == joined => (retained=replaced)
CurrentAdmission == state="Admitted" => authorizedRevision=revision
PublishedEffect == state="Published" => retained /\ live
====
