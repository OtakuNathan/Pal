---- MODULE SemanticDraftSafety ----
EXTENDS SemanticDraftPhase
VARIABLES parts,tools,reason,asked,emptyLength,published,last
vars == <<state,event,parts,tools,reason,asked,emptyLength,published,last>>
Reasons == {"stop","tools","length","filter"}
SafetyInit ==
  /\ Init /\ parts=FALSE /\ tools=FALSE /\ reason="none"
  /\ asked="none" /\ emptyLength=FALSE /\ published=FALSE /\ last="init"
Write ==
  /\ state="Open" /\ Next /\ event'="Write"
  /\ parts'=TRUE /\ tools' \in BOOLEAN /\ (tools => tools')
  /\ last'="write"
  /\ UNCHANGED <<reason,asked,emptyLength,published>>
Identity ==
  /\ state \in {"Open","Finished"} /\ Next /\ event'="Identity"
  /\ last'="identity"
  /\ UNCHANGED <<parts,tools,reason,asked,emptyLength,published>>
Commit ==
  /\ state \in {"Open","Finished"} /\ Next /\ event'="Commit"
  /\ last'="commit"
  /\ UNCHANGED <<parts,tools,reason,asked,emptyLength,published>>
Mark ==
  /\ \E r \in Reasons:
    /\ reason \in {"none",r}
    /\ Next /\ event'="Mark"
    /\ asked'=IF reason="none" THEN r ELSE asked
    /\ reason'=r /\ last'="mark"
  /\ UNCHANGED <<parts,tools,emptyLength,published>>
Seal ==
  /\ state="Finished" /\ Next /\ event'="Seal"
  /\ (parts \/ reason="filter") /\ (reason="length" \/ (tools = (reason="tools")))
  /\ published'=TRUE /\ emptyLength'=FALSE /\ last'="seal"
  /\ UNCHANGED <<parts,tools,reason,asked>>
SealEmpty ==
  /\ state="Finished" /\ Next /\ event'="Seal"
  /\ ~parts /\ reason="length"
  /\ published'=TRUE /\ emptyLength'=TRUE /\ last'="sealempty"
  /\ UNCHANGED <<parts,tools,reason,asked>>
Refuse ==
  /\ Next /\ event'="Refuse" /\ last'="refuse"
  /\ UNCHANGED <<parts,tools,reason,asked,emptyLength,published>>
SafetyNext == Write \/ Identity \/ Commit \/ Mark \/ Seal \/ SealEmpty \/ Refuse
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
WriteOpen == last="write" => state="Open" /\ reason="none"
Marked == state \in {"Finished","Sealed"} => reason \in Reasons
FinishStable == reason=asked
PublicationExact == published = (state="Sealed")
SealContent == published => IF emptyLength THEN ~parts /\ reason="length"
                                       ELSE (parts \/ reason="filter") /\ (reason="length" \/ (tools = (reason="tools")))
TerminalQuiet == state \in {"Sealed","Refused"} => last \in {"seal","sealempty","refuse"}
====
