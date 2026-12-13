---- MODULE DialogueEffectBindingSafety ----
EXTENDS Naturals
\* The actual two generated relations remain the state authorities. This
\* companion models the native ordinary text port's receipt binding.
VARIABLES program,pe,domain,de,next,pending,claimed,priorPending,last,opened,accepted,roundSeen,replied,closed
P == INSTANCE TurnProgramPhase WITH state <- program, event <- pe
D == INSTANCE DialoguePhase WITH state <- domain, event <- de
vars == <<program,pe,domain,de,next,pending,claimed,priorPending,last,opened,accepted,roundSeen,replied,closed>>
Limit == 8
Init ==
  /\ P!Init /\ domain="Ready" /\ de="NONE"
  /\ next=1 /\ pending=0 /\ claimed=0 /\ priorPending=0 /\ last="init"
  /\ opened=FALSE /\ accepted=FALSE /\ roundSeen=FALSE /\ replied=FALSE /\ closed=FALSE
Arm ==
  /\ pending=0 /\ next<=Limit /\ program# "Released"
  /\ pending'=next /\ next'=next+1 /\ last'="arm"
  /\ UNCHANGED <<program,pe,domain,de,claimed,opened,accepted,roundSeen,replied,closed>>
Claim ==
  /\ pending#0
  /\ \E ticket \in 1..Limit:
       /\ ticket=pending /\ claimed'=ticket
  /\ pending'=0 /\ UNCHANGED next /\ last'="join"
Allowed ==
  CASE program="Open" -> {"Begin","RecordOpened","SaveOpening","OpeningSaveJoined","OpeningSaveRefused"}
  [] program="Preflight" -> {"PrepareRecord","Measure","Prepared","CloseRecord"}
  [] program="Generate" -> {"Open","Observe","Join","DraftReady","CloseRecord"}
  [] program="Accept" -> {"AcceptDraft","CloseRecord"}
  [] program="Seal" -> {"SaveRound","RoundSaveJoined","RoundSaveRefused"}
  [] program="Close" -> {"CloseRecord","Save","Finish","Fault"}
  [] OTHER -> {}
DomainProgress ==
  /\ pending#0 /\ D!Next /\ de' \in Allowed
  /\ opened' = (opened \/ de'="RecordOpened")
  /\ accepted' = (accepted \/ de'="AcceptDraft")
  /\ roundSeen' = (roundSeen \/ de'\in {"RoundSaveJoined","RoundSaveRefused"})
  /\ closed' = (closed \/ (domain="Saving" /\ de'="Finish"))
  /\ last'="domain"
  /\ UNCHANGED <<program,pe,next,pending,claimed,replied>>
Advance ==
  /\ Claim /\ P!Next
  /\ CASE program="Open" -> (domain="OpeningSettled" /\ pe'="Opened")
     [] program="Preflight" -> (domain="Prepared" /\ pe'="GenerateReady")
     [] program="Generate" -> (domain="Draft" /\ pe'="DraftReady")
     [] program="Accept" -> (domain="ClosingRecord" /\ accepted /\ pe'="SealReady")
     [] program="Seal" -> (domain="RoundSettled" /\ roundSeen /\ pe'="ReplyReady")
     [] OTHER -> FALSE
  /\ UNCHANGED <<domain,de,opened,accepted,roundSeen,replied,closed>>
FailOrStop ==
  /\ pending=0 /\ P!Next /\ pe'="Finish"
  /\ last'="stop"
  /\ UNCHANGED <<domain,de,next,pending,claimed,opened,accepted,roundSeen,replied,closed>>
RejectWork ==
  /\ program \in {"Preflight","Generate","Accept"} /\ domain="ClosingRecord" /\ ~accepted
  /\ Claim /\ P!Next /\ pe'="Finish"
  /\ UNCHANGED <<domain,de,opened,accepted,roundSeen,replied,closed>>
Reply ==
  /\ program="Reply" /\ roundSeen /\ accepted
  /\ Claim /\ P!Next /\ pe'="Finish"
  /\ replied' \in BOOLEAN
  /\ UNCHANGED <<domain,de,opened,accepted,roundSeen,closed>>
Release ==
  /\ program="Close" /\ (closed \/ (~opened /\ domain="Ready"))
  /\ Claim /\ P!Next /\ pe'="Release"
  /\ UNCHANGED <<domain,de,opened,accepted,roundSeen,replied,closed>>
Next ==
  /\ (Arm \/ DomainProgress \/ Advance \/ FailOrStop \/ RejectWork \/ Reply \/ Release)
  /\ priorPending'=pending
Spec == Init /\ [][Next]_vars
ExactJoin == last="join" => priorPending#0 /\ claimed=priorPending
OpeningBeforePreflight == program \in {"Preflight","Generate","Accept","Seal","Reply"} => opened
RoundAfterAcceptance == roundSeen => accepted
NoReplyBeforeSeal == replied => roundSeen /\ accepted
ReplyPhaseSealed == program="Reply" => roundSeen /\ domain="RoundSettled"
ReleaseAfterClose == program="Released" => closed \/ ~opened
====
