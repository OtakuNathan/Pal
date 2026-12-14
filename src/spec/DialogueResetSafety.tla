---- MODULE DialogueResetSafety ----
EXTENDS DialoguePhase, Naturals
\* Manual reset advice is a one-use owner-local observation. The actual
\* FF storage receipt is modeled separately from authorization.
VARIABLES next,rev,offer,offeredRev,alive,pending,received,consumed,admitted,
          saved,archive,published,last,claimed,priorPending
vars == <<state,event,next,rev,offer,offeredRev,alive,pending,received,consumed,admitted,
          saved,archive,published,last,claimed,priorPending>>
Limit == 5
SafetyInit ==
  /\ Init /\ next=1 /\ rev=0 /\ offer=0 /\ offeredRev=0 /\ alive=FALSE
  /\ pending=0 /\ received=0 /\ consumed=0 /\ admitted=FALSE
  /\ saved=FALSE /\ archive=FALSE /\ published=FALSE
  /\ last="init" /\ claimed=0 /\ priorPending=0
Boot ==
  /\ state="Boot" /\ Next /\ event'="Restore"
  /\ UNCHANGED <<next,rev,offer,offeredRev,alive,pending,received,consumed,admitted,saved,archive,published,last,claimed>>
Restored ==
  /\ state="Restoring" /\ Next /\ event'="Restored"
  /\ UNCHANGED <<next,rev,offer,offeredRev,alive,pending,received,consumed,admitted,saved,archive,published,last,claimed>>
Offer ==
  /\ state="Ready" /\ pending=0 /\ next<=Limit
  /\ offer'=next /\ next'=next+1 /\ offeredRev'=rev /\ alive'=TRUE /\ last'="offer"
  /\ UNCHANGED <<state,event,rev,pending,received,consumed,admitted,saved,archive,published,claimed>>
Expire ==
  /\ state="Ready" /\ offer#0 /\ alive /\ alive'=FALSE /\ last'="expire"
  /\ UNCHANGED <<state,event,next,rev,offer,offeredRev,pending,received,consumed,admitted,saved,archive,published,claimed>>
Invalidate ==
  /\ state="Ready" /\ offer#0 /\ offer'=0 /\ alive'=FALSE /\ last'="invalidate"
  /\ UNCHANGED <<state,event,next,rev,offeredRev,pending,received,consumed,admitted,saved,archive,published,claimed>>
Revise ==
  /\ state="Ready" /\ rev<2 /\ rev'=rev+1 /\ last'="revise"
  /\ UNCHANGED <<state,event,next,offer,offeredRev,alive,pending,received,consumed,admitted,saved,archive,published,claimed>>
Submit ==
  /\ state="Ready" /\ pending=0 /\ offer#0 /\ alive /\ rev=offeredRev /\ next<=Limit
  /\ \E confirm \in 1..Limit:
       /\ confirm=offer
       /\ admitted'=(confirm=offer /\ alive /\ rev=offeredRev)
       /\ consumed'=offer
  /\ Next /\ event'="Reset"
  /\ offer'=0 /\ alive'=FALSE /\ pending'=next /\ next'=next+1 /\ received'=0
  /\ saved'=FALSE /\ archive'=FALSE /\ published'=FALSE /\ last'="submit"
  /\ UNCHANGED <<rev,offeredRev,claimed>>
Complete ==
  /\ state="Resetting" /\ pending#0 /\ received=0 /\ received'=pending
  /\ saved' \in BOOLEAN /\ archive' \in BOOLEAN /\ (archive' => saved')
  /\ last'="physical"
  /\ UNCHANGED <<state,event,next,rev,offer,offeredRev,alive,pending,consumed,admitted,published,claimed>>
Take ==
  /\ state="Resetting" /\ pending#0 /\ received=pending
  /\ \E claim \in 1..Limit:
       /\ claim=pending /\ claimed'=claim
  /\ Next /\ event'=(IF saved /\ archive THEN "Finish" ELSE "Fault")
  /\ published'=saved /\ pending'=0 /\ received'=0 /\ last'="take"
  /\ UNCHANGED <<next,rev,offer,offeredRev,alive,consumed,admitted,saved,archive>>
Close ==
  /\ pending=0 /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<next,rev,offer,offeredRev,alive,pending,received,consumed,admitted,saved,archive,published,claimed>>
SafetyNext ==
  /\ (Boot \/ Restored \/ Offer \/ Expire \/ Invalidate \/ Revise \/ Submit \/ Complete \/ Take \/ Close)
  /\ priorPending'=pending
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
AuthorizedSubmit == state="Resetting" => admitted /\ consumed#0 /\ offer=0
ExactJoin == last="take" => claimed=priorPending
KnownPublication == published => saved
ReadyAfterArchive == state="Ready" /\ last="take" => published /\ archive /\ saved
SingleCredit == (state="Resetting" => pending#0) /\ (state \in {"Ready","Faulted","Closed"} => pending=0)
====
