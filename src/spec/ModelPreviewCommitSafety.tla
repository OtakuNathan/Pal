---- MODULE ModelPreviewCommitSafety ----
EXTENDS ModelHostStreamPhase, Naturals, Sequences, FiniteSets
VARIABLES callSeen, commits, captured, saved, readDone, observed
vars == <<state,event,callSeen,commits,captured,saved,readDone,observed>>
Items == {1,2}
Members(s) == {s[i] : i \in 1..Len(s)}
SafetyInit ==
  /\ Init /\ callSeen=FALSE /\ commits= <<>>
  /\ captured=FALSE /\ saved= <<>> /\ readDone=FALSE /\ observed= <<>>
Publish ==
  /\ state="Prepared" /\ Next /\ event'="Publish"
  /\ UNCHANGED <<callSeen,commits,captured,saved,readDone,observed>>
Refuse ==
  /\ state="Prepared" /\ Next /\ event'="Refuse"
  /\ UNCHANGED <<callSeen,commits,captured,saved,readDone,observed>>
Pull ==
  /\ state="Open" /\ Next /\ event'="BeginPull"
  /\ UNCHANGED <<callSeen,commits,captured,saved,readDone,observed>>
Tool ==
  /\ state="Pulling" /\ Next /\ event'="PullJoined"
  /\ callSeen'=TRUE
  /\ UNCHANGED <<commits,captured,saved,readDone,observed>>
\* Item 2 represents a commitment whose exact call must have been observed.
\* The ordered prefix is extended only by a fresh admitted item.
Commit ==
  /\ state="Pulling" /\ Next /\ event'="PullJoined"
  /\ \E item \in Items:
       /\ item#2 \/ callSeen
       /\ commits'=IF item \in Members(commits) THEN commits ELSE Append(commits,item)
  /\ UNCHANGED <<callSeen,captured,saved,readDone,observed>>
Idle ==
  /\ state="Pulling" /\ Next /\ event'="PullJoined"
  /\ UNCHANGED <<callSeen,commits,captured,saved,readDone,observed>>
\* Capture abstracts retaining a detached receipt at a joined observation.
Capture ==
  /\ state="Open" /\ ~captured
  /\ captured'=TRUE /\ saved'=commits
  /\ UNCHANGED <<state,event,callSeen,commits,readDone,observed>>
Read ==
  /\ captured /\ ~readDone
  /\ readDone'=TRUE /\ observed'=saved
  /\ UNCHANGED <<state,event,callSeen,commits,captured,saved>>
BeginClose ==
  /\ state="Open" /\ Next /\ event'="BeginClose"
  /\ UNCHANGED <<callSeen,commits,captured,saved,readDone,observed>>
Join ==
  /\ state="Closing" /\ Next /\ event'="Join"
  /\ callSeen'=FALSE /\ commits'= <<>>
  /\ UNCHANGED <<captured,saved,readDone,observed>>
SafetyNext == Publish \/ Refuse \/ Pull \/ Tool \/ Commit \/ Idle \/ Capture \/ Read \/ BeginClose \/ Join
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactLink == 2 \in Members(commits) => callSeen
UniqueCommit == Len(commits)=Cardinality(Members(commits))
FrozenPrefix == captured /\ state#"Closed" => saved=SubSeq(commits,1,Len(saved))
ExactRead == readDone => observed=saved
====
