---- MODULE ReviewStateSafety ----
EXTENDS ReviewStatePhase, Naturals, Sequences
VARIABLES rev, drafts, auth, requestRev, receiptOK, digestOK, last,
          previousRev, previousDrafts, previousAuth, previousState
vars == <<state,event,rev,drafts,auth,requestRev,receiptOK,digestOK,last,
          previousRev,previousDrafts,previousAuth,previousState>>
Decisions == {"pending","accepted","skipped"}
Marked == \A i \in DOMAIN drafts: drafts[i]#"pending"
Accepted == \E i \in DOMAIN drafts: drafts[i]="accepted"
SafetyInit ==
  /\ Init /\ rev=1 /\ drafts= <<"pending","pending">> /\ auth=FALSE
  /\ requestRev=0 /\ receiptOK=FALSE /\ digestOK=FALSE /\ last="init"
  /\ previousRev=rev /\ previousDrafts=drafts /\ previousAuth=auth /\ previousState=state

EditDraft ==
  /\ rev<6 /\ requestRev' \in 0..6 /\ requestRev'=rev
  /\ Next /\ event'="Edit"
  /\ \E i \in DOMAIN drafts, decision \in Decisions: drafts'=[drafts EXCEPT ![i]=decision]
  /\ auth'=FALSE /\ rev'=rev+1 /\ last'="edit"
  /\ UNCHANGED <<receiptOK,digestOK>>

AuthorizeBatch ==
  /\ rev<6 /\ Marked /\ Accepted
  /\ requestRev' \in 0..6 /\ requestRev'=rev
  /\ Next /\ event'="Authorize"
  /\ auth'=TRUE /\ rev'=rev+1 /\ last'="authorize"
  /\ UNCHANGED <<drafts,receiptOK,digestOK>>

CompleteEmpty ==
  /\ rev<5 /\ Marked /\ ~Accepted
  /\ requestRev' \in 0..6 /\ requestRev'=rev
  /\ Next /\ event'="CompleteEmpty"
  /\ auth'=FALSE /\ drafts'= <<>> /\ rev'=rev+2 /\ last'="empty"
  /\ UNCHANGED <<receiptOK,digestOK>>

CompleteReceipt ==
  /\ rev<6 /\ auth /\ receiptOK' \in BOOLEAN /\ receiptOK'=TRUE
  /\ Next /\ event'="CompleteReceipt"
  /\ auth'=FALSE /\ drafts'= <<>> /\ rev'=rev+1 /\ last'="receipt"
  /\ UNCHANGED <<requestRev,digestOK>>

FailReceipt ==
  /\ rev<6 /\ auth /\ Next /\ event'="Fail"
  /\ rev'=rev+1 /\ last'="fail"
  /\ UNCHANGED <<drafts,auth,requestRev,receiptOK,digestOK>>

Invalidate ==
  /\ rev<6 /\ Next /\ event'="Invalidate"
  /\ auth'=FALSE /\ drafts'= <<>> /\ rev'=rev+1 /\ last'="invalidated"
  /\ UNCHANGED <<requestRev,receiptOK,digestOK>>

Resume ==
  /\ rev<6 /\ rev'=rev+1 /\ last'="resume"
  /\ UNCHANGED <<state,event,drafts,auth,requestRev,receiptOK,digestOK>>

Stale ==
  /\ state#"Completed" /\ requestRev' \in 0..6 /\ requestRev'#rev
  /\ last'="stale"
  /\ UNCHANGED <<state,event,rev,drafts,auth,receiptOK,digestOK>>

AdmitSubmission ==
  /\ state="Authorized" /\ auth /\ digestOK' \in BOOLEAN /\ digestOK'=TRUE
  /\ last'="admitted"
  /\ UNCHANGED <<state,event,rev,drafts,auth,requestRev,receiptOK>>

SafetyNext ==
  /\ (EditDraft \/ AuthorizeBatch \/ CompleteEmpty \/ CompleteReceipt \/ FailReceipt \/ Invalidate \/ Resume \/ Stale \/ AdmitSubmission)
  /\ previousRev'=rev /\ previousDrafts'=drafts /\ previousAuth'=auth /\ previousState'=state
SafetySpec == SafetyInit /\ [][SafetyNext]_vars

ReviewType == TypeOK /\ rev \in 1..6 /\ drafts \in Seq(Decisions) /\ Len(drafts) \in {0,2} /\ auth \in BOOLEAN
RevisionExact ==
  /\ last \in {"edit","authorize","empty"} => requestRev=previousRev
  /\ last="empty" => rev=previousRev+2
  /\ last \in {"edit","authorize","receipt","fail","resume","invalidated"} => rev=previousRev+1
EditClears == last="edit" => ~auth /\ state="Reviewing"
AuthorizationExact == auth => state \in {"Authorized","Failed"} /\ Marked /\ Accepted
SubmissionExact == last="admitted" => state="Authorized" /\ auth /\ digestOK /\ rev=previousRev
ReceiptExact == last="receipt" => previousAuth /\ receiptOK /\ previousState \in {"Authorized","Failed"}
EmptyExact == last="empty" => \A i \in DOMAIN previousDrafts: previousDrafts[i]="skipped"
CompletedExact == state="Completed" => ~auth /\ drafts= <<>>
StalePreserved == last="stale" => rev=previousRev /\ drafts=previousDrafts /\ auth=previousAuth /\ state=previousState
====
