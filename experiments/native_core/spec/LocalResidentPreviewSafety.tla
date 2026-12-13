---- MODULE LocalResidentPreviewSafety ----
EXTENDS LocalResidentTextPhase, Naturals, Sequences
\* One exact local route's accepted prefix and physical outbox credits.
\* The independent SocketOutboxPhase verifies its physical lifecycle.
VARIABLES route,next,prefix,paused,terminal,attempts,claimed,canonical,presented,
          batch,attached,admitted,joined,last,beforeRoute,beforePaused,beforeAttempts
Limit == 2
Alphabet == {"a","b"}
Words == {<<>>,<<"a">>,<<"b">>,<<"a","b">>,<<"b","a">>}
vars == <<state,event,route,next,prefix,paused,terminal,attempts,claimed,canonical,presented,
          batch,attached,admitted,joined,last,beforeRoute,beforePaused,beforeAttempts>>
SafetyInit ==
  /\ Init /\ route=0 /\ next=1 /\ prefix= <<>> /\ paused=FALSE /\ terminal=FALSE
  /\ attempts=[r \in 1..Limit |-> 0] /\ claimed=0 /\ canonical= <<>> /\ presented= <<>>
  /\ batch="none" /\ attached=FALSE /\ admitted=0 /\ joined=0 /\ last="init"
  /\ beforeRoute=0 /\ beforePaused=FALSE /\ beforeAttempts=[r \in 1..Limit |-> 0]
Start ==
  /\ Next /\ event'="Start" /\ last'="start"
  /\ UNCHANGED <<route,next,prefix,paused,terminal,attempts,claimed,canonical,presented,batch,attached,admitted,joined>>
Offer ==
  /\ state="Serving" /\ route=0 /\ batch="none" /\ next<=Limit
  /\ route'=next /\ next'=next+1 /\ prefix'= <<>> /\ paused'=FALSE /\ terminal'=FALSE /\ last'="offer"
  /\ UNCHANGED <<state,event,attempts,claimed,canonical,presented,batch,attached,admitted,joined>>
Exact ==
  /\ route#0 /\ \E observed \in 1..Limit: observed=route /\ claimed'=observed
Preview ==
  /\ state \in {"Serving","Draining"} /\ Exact /\ ~terminal /\ ~paused /\ batch="none" /\ Len(prefix)<2
  /\ \E symbol \in Alphabet: prefix'=Append(prefix,symbol)
  /\ batch'="preview" /\ attached'=FALSE /\ admitted'=admitted+1 /\ last'="preview"
  /\ UNCHANGED <<state,event,route,next,paused,terminal,attempts,canonical,presented,joined>>
Pause ==
  /\ state \in {"Serving","Draining"} /\ route#0 /\ ~terminal /\ ~paused
  /\ paused'=TRUE /\ last'="pause"
  /\ UNCHANGED <<state,event,route,next,prefix,terminal,attempts,claimed,canonical,presented,batch,attached,admitted,joined>>
PreviewJoin ==
  /\ batch="preview" /\ batch'="none" /\ joined'=joined+1 /\ last'="preview-join"
  /\ UNCHANGED <<state,event,route,next,prefix,paused,terminal,attempts,claimed,canonical,presented,attached,admitted>>
PrefixOf(p,c) == Len(p)<=Len(c) /\ SubSeq(c,1,Len(p))=p
Terminal ==
  /\ state \in {"Serving","Draining"} /\ Exact /\ ~terminal /\ batch \in {"none","preview"}
  /\ terminal'=TRUE /\ attempts'=[attempts EXCEPT ![route]=@+1]
  /\ attached'=(batch="preview") /\ batch'="terminal"
Success ==
  /\ Terminal /\ canonical' \in Words /\ PrefixOf(prefix,canonical')
  /\ presented'=prefix \o SubSeq(canonical',Len(prefix)+1,Len(canonical')) /\ last'="success"
  /\ UNCHANGED <<state,event,route,next,prefix,paused,admitted,joined>>
Failure ==
  /\ Terminal /\ last'="failure" /\ presented'=prefix
  /\ UNCHANGED <<state,event,route,next,prefix,paused,canonical,admitted,joined>>
Settle ==
  /\ route#0 /\ terminal /\ route'=0 /\ terminal'=FALSE /\ last'="settle"
  /\ UNCHANGED <<state,event,next,prefix,paused,attempts,claimed,canonical,presented,batch,attached,admitted,joined>>
TerminalJoin ==
  /\ batch="terminal" /\ batch'="none" /\ attached'=FALSE
  /\ joined'=(IF attached THEN joined+1 ELSE joined) /\ last'="terminal-join"
  /\ UNCHANGED <<state,event,route,next,prefix,paused,terminal,attempts,claimed,canonical,presented,admitted>>
Stop ==
  /\ Next /\ event'="Stop" /\ last'="stop"
  /\ UNCHANGED <<route,next,prefix,paused,terminal,attempts,claimed,canonical,presented,batch,attached,admitted,joined>>
Close ==
  /\ route=0 /\ batch="none" /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<route,next,prefix,paused,terminal,attempts,claimed,canonical,presented,batch,attached,admitted,joined>>
Finished ==
  /\ Next /\ event'="Joined" /\ last'="joined"
  /\ UNCHANGED <<route,next,prefix,paused,terminal,attempts,claimed,canonical,presented,batch,attached,admitted,joined>>
SafetyNext ==
  /\ (Start \/ Offer \/ Preview \/ Pause \/ PreviewJoin \/ Success \/ Failure \/ Settle \/ TerminalJoin \/ Stop \/ Close \/ Finished)
  /\ beforeRoute'=route /\ beforePaused'=paused /\ beforeAttempts'=attempts
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactRoute == last \in {"preview","success","failure"} => claimed=beforeRoute /\ beforeRoute#0
NoPreviewAfterPause == last="preview" => ~beforePaused
PreviewNotTerminal == last="preview" => attempts=beforeAttempts
OneTerminal == \A r \in 1..Limit: attempts[r]<=1
CanonicalExactlyOnce == last="success" => presented=canonical
PreviewCredits == joined<=admitted
DrainBeforeClose == state \in {"Closing","Closed"} => route=0 /\ batch="none" /\ joined=admitted
====
