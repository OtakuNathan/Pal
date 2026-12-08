---- MODULE ModuleBackgroundSafety ----
EXTENDS ModuleBackgroundPhase, Naturals, FiniteSets
VARIABLES generation, lastGeneration, serial, active, selectedGeneration, selectedToken,
          previousActive, previousGeneration, previousState, last
vars == <<state,event,generation,lastGeneration,serial,active,selectedGeneration,selectedToken,
          previousActive,previousGeneration,previousState,last>>

SafetyInit ==
  /\ Init /\ generation=1 /\ lastGeneration=1 /\ serial=0 /\ active={}
  /\ selectedGeneration=0 /\ selectedToken=0 /\ previousActive={}
  /\ previousGeneration=1 /\ previousState="Open" /\ last="init"

Acquire ==
  /\ generation#0 /\ serial<4 /\ Next /\ event'="Acquire"
  /\ serial'=serial+1 /\ active'=active \cup {serial'}
  /\ selectedGeneration'=generation /\ selectedToken'=serial'
  /\ last'="acquire" /\ UNCHANGED <<generation,lastGeneration>>

Close ==
  /\ generation#0 /\ Next /\ event'="Close"
  /\ selectedGeneration' \in 1..2 /\ selectedToken' \in 1..4
  /\ active'=IF selectedGeneration'=generation THEN active\{selectedToken'} ELSE active
  /\ last'="close" /\ UNCHANGED <<generation,lastGeneration,serial>>

Retire ==
  /\ generation#0 /\ active={} /\ Next /\ event'="Retire"
  /\ last'="retire" /\ UNCHANGED <<generation,lastGeneration,serial,active,selectedGeneration,selectedToken>>

Resume ==
  /\ generation#0 /\ Next /\ event'="Resume"
  /\ last'="resume" /\ UNCHANGED <<generation,lastGeneration,serial,active,selectedGeneration,selectedToken>>

Unload ==
  /\ generation#0 /\ active={} /\ generation'=0
  /\ state'="Retired" /\ last'="unload"
  /\ UNCHANGED <<event,lastGeneration,serial,active,selectedGeneration,selectedToken>>

Mount ==
  /\ generation=0 /\ lastGeneration<2 /\ lastGeneration'=lastGeneration+1
  /\ generation'=lastGeneration' /\ state'="Open" /\ last'="mount"
  /\ UNCHANGED <<event,serial,active,selectedGeneration,selectedToken>>

SafetyNext ==
  /\ (Acquire \/ Close \/ Retire \/ Resume \/ Unload \/ Mount)
  /\ previousActive'=active /\ previousGeneration'=generation /\ previousState'=state

SafetySpec == SafetyInit /\ [][SafetyNext]_vars
OwnerType ==
  /\ TypeOK /\ generation \in 0..2 /\ lastGeneration \in 1..2
  /\ serial \in 0..4 /\ active \subseteq 1..serial
NoRetiredWork == state="Retired" => active={}
NoUnloadWithWork == last="unload" => previousActive={}
NoAcquireRetired == last="acquire" => previousGeneration#0 /\ previousState="Open"
ExactClose ==
  last="close" => active=IF selectedGeneration=previousGeneration
                         THEN previousActive\{selectedToken} ELSE previousActive
====
