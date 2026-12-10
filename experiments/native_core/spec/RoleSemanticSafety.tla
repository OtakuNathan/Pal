---- MODULE RoleSemanticSafety ----
EXTENDS RoleSemanticPhase, Naturals
\* Finite stream with at most two retry/update/attempt observations.
VARIABLES retries, seq, observedSeq, advice, accepted, attempts, joined, last
vars == <<state,event,retries,seq,observedSeq,advice,accepted,attempts,joined,last>>
SafetyInit ==
  /\ Init /\ retries=0 /\ seq=0 /\ observedSeq=0 /\ advice=FALSE
  /\ accepted=FALSE /\ attempts=0 /\ joined=FALSE /\ last="init"
Retry ==
  /\ state="Before" /\ retries<2 /\ Next /\ event'="Retry"
  /\ retries'=retries+1 /\ last'="retry"
  /\ UNCHANGED <<seq,observedSeq,advice,accepted,attempts,joined>>
Accept ==
  /\ state="Before" /\ Next /\ event'="Accept"
  /\ accepted'=TRUE /\ last'="accept"
  /\ UNCHANGED <<retries,seq,observedSeq,advice,attempts,joined>>
Advice ==
  /\ state="Before" /\ retries=0 /\ Next /\ event'="Advice"
  /\ advice'=TRUE /\ last'="advice"
  /\ UNCHANGED <<retries,seq,observedSeq,accepted,attempts,joined>>
Attempt ==
  /\ state="Accepted" /\ attempts<2 /\ Next /\ event'="Attempt"
  /\ attempts'=attempts+1 /\ last'="attempt"
  /\ UNCHANGED <<retries,seq,observedSeq,advice,accepted,joined>>
Update ==
  /\ state="Accepted" /\ seq<2 /\ Next /\ event' \in {"Update","Finish"}
  /\ observedSeq' \in 0..2 /\ observedSeq'=seq
  /\ seq'=seq+1 /\ last'="update"
  /\ UNCHANGED <<retries,advice,accepted,attempts,joined>>
Join ==
  /\ state="Terminal" /\ ~joined /\ Next /\ event'="Join" /\ joined'=TRUE /\ last'="join"
  /\ UNCHANGED <<retries,seq,observedSeq,advice,accepted,attempts>>
Refuse == UNCHANGED vars
SafetyNext == Retry \/ Accept \/ Advice \/ Attempt \/ Update \/ Join \/ Refuse
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
NoProviderAdvice == advice => (~accepted /\ retries=0)
ExactSequence == last="update" => observedSeq+1=seq
UpdateAfterAcceptance == (seq>0 \/ attempts>0) => accepted
JoinedTerminal == joined => state="Joined"
====
