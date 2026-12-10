---- MODULE ConfigurationDirectorySafety ----
EXTENDS Naturals, FiniteSets
\* Composition guard abstraction. Membership and work topology are
\* checked separately from the generated ModuleName, PortName and
\* ModuleBackground relations. This model checks their atomic admission
\* and retirement at the enclosing resident configuration boundary.
Directories == {1,2}
Base == {"identity", "model", "memory"}
Queries == Base \cup {"plugins"}
Expected(d) == IF d=1 THEN Base ELSE Queries
Tokens == [directory: Directories, query: Queries, serial: 1..3]
VARIABLES published, built, active, serial, selected, offered, before, beforePublished, last
vars == <<published,built,active,serial,selected,offered,before,beforePublished,last>>
Init ==
  /\ published = [d \in Directories |-> {}]
  /\ built = {} /\ active = {} /\ serial = 0
  /\ selected = 1
  /\ offered = [directory |-> 1, query |-> "identity", serial |-> 1]
  /\ before = active /\ beforePublished = published /\ last = "init"

Build ==
  /\ selected' \in Directories \ built
  /\ \E candidate \in SUBSET Queries:
       /\ published' = [published EXCEPT ![selected'] = IF candidate=Expected(selected') THEN candidate ELSE {}]
       /\ built' = IF candidate=Expected(selected') THEN built \cup {selected'} ELSE built
  /\ last' = "build"
  /\ UNCHANGED <<active,serial,offered>>

Acquire ==
  /\ selected' \in Directories /\ serial < 3
  /\ \E q \in published[selected']:
       /\ offered' = [directory |-> selected', query |-> q, serial |-> serial+1]
  /\ active' = active \cup {offered'} /\ serial' = serial+1
  /\ last' = "acquire"
  /\ UNCHANGED <<published,built>>

Settle ==
  /\ selected' \in Directories /\ offered' \in Tokens
  /\ active' = IF selected'=offered'.directory THEN active \ {offered'} ELSE active
  /\ last' = "settle"
  /\ UNCHANGED <<published,built,serial>>

Retire ==
  /\ selected' \in built
  /\ \A token \in active: token.directory # selected'
  /\ published' = [published EXCEPT ![selected'] = {}]
  /\ last' = "retire"
  /\ UNCHANGED <<built,active,serial,offered>>

Next ==
  /\ (Build \/ Acquire \/ Settle \/ Retire)
  /\ before' = active /\ beforePublished' = published
TypeOK ==
  /\ published \in [Directories -> SUBSET Queries] /\ built \subseteq Directories
  /\ active \subseteq Tokens /\ serial \in 0..3
  /\ selected \in Directories /\ offered \in Tokens
CompletePublication == \A d \in Directories: published[d] \in {{}, Expected(d)}
NoOutstandingWithdrawal == \A token \in active: token.query \in published[token.directory]
ExactRetirement == last="retire" => \A token \in before: token.directory # selected
ExactSettlement == last="settle" =>
  active = IF selected=offered.directory THEN before \ {offered} ELSE before
Spec == Init /\ [][Next]_vars
====
