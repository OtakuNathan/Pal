---- MODULE PortRosterSafety ----
EXTENDS PortNameRelation, Naturals
Names == {"a", "b"}
VARIABLES bindings, contracts, serial, selected, offered, phase, valid,
          previous, previousContract, last
vars == <<state,event,bindings,contracts,serial,selected,offered,phase,valid,previous,previousContract,last>>

SafetyInit ==
  /\ Init /\ bindings=[n \in Names |-> 0] /\ contracts=[n \in Names |-> 0]
  /\ serial=0 /\ selected="a" /\ offered=0 /\ phase="Ready" /\ valid=FALSE
  /\ previous=bindings /\ previousContract=0 /\ last="init"

Observe ==
  /\ phase="Ready" /\ selected' \in Names /\ offered' \in 0..4
  /\ state'=IF bindings[selected']=0 THEN "Vacant"
             ELSE IF offered'=bindings[selected'] THEN "Self" ELSE "Other"
  /\ phase'="Observed" /\ last'="observe"
  /\ UNCHANGED <<event,bindings,contracts,serial,valid,previousContract>>

PublishOne ==
  /\ phase="Observed" /\ serial<4
  /\ Next /\ event'="Publish"
  /\ serial'=serial+1 /\ bindings'=[bindings EXCEPT ![selected]=serial']
  /\ phase'="Ready" /\ last'="publish"
  /\ UNCHANGED <<contracts,selected,offered,valid,previousContract>>

WithdrawOne ==
  /\ phase="Observed" /\ Next /\ event'="Withdraw"
  /\ bindings'=IF state="Self" THEN [bindings EXCEPT ![selected]=0] ELSE bindings
  /\ phase'="Ready" /\ last'="withdraw"
  /\ UNCHANGED <<contracts,serial,selected,offered,valid,previousContract>>

StageBatch ==
  /\ phase="Ready" /\ serial<3 /\ valid' \in BOOLEAN
  /\ phase'="Batch" /\ last'="stage"
  /\ UNCHANGED <<state,event,bindings,contracts,serial,selected,offered,previousContract>>

Batch ==
  /\ phase="Batch"
  /\ bindings'=IF valid THEN [n \in Names |-> IF n="a" THEN serial+1 ELSE serial+2] ELSE bindings
  /\ serial'=IF valid THEN serial+2 ELSE serial
  /\ phase'="Ready" /\ last'=IF valid THEN "batch" ELSE "refused"
  /\ UNCHANGED <<state,event,contracts,selected,offered,valid,previousContract>>

Declare ==
  /\ phase="Ready" /\ selected' \in Names /\ offered' \in 1..2
  /\ previousContract'=contracts[selected']
  /\ contracts'=[contracts EXCEPT ![selected']=IF @=0 THEN offered' ELSE @]
  /\ last'="declare"
  /\ UNCHANGED <<state,event,bindings,serial,phase,valid>>

SafetyNext ==
  /\ (Observe \/ PublishOne \/ WithdrawOne \/ StageBatch \/ Batch \/ Declare)
  /\ previous'=bindings

SafetySpec == SafetyInit /\ [][SafetyNext]_vars
RosterType ==
  /\ TypeOK /\ bindings \in [Names -> 0..4] /\ contracts \in [Names -> 0..2]
  /\ serial \in 0..4 /\ \A n \in Names: bindings[n]<=serial
  /\ selected \in Names /\ offered \in 0..4 /\ phase \in {"Ready","Observed","Batch"} /\ valid \in BOOLEAN
ExactWithdraw ==
  last="withdraw" => bindings=IF previous[selected]#0 /\ offered=previous[selected]
                             THEN [previous EXCEPT ![selected]=0] ELSE previous
BatchAtomic ==
  /\ last="batch" => \A n \in Names: bindings[n]#0 /\ bindings[n]#previous[n]
  /\ last="refused" => bindings=previous
ContractStable ==
  last="declare" /\ previousContract#0 => contracts[selected]=previousContract
====
