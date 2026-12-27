\* GENERATED from publication_slot.inc -- DO NOT EDIT
\* Concurrent multi-actor single-word CAS model for PublicationSlot.
\* Extend PublicationSlot in a separate module for custom properties or mutants.
---- MODULE PublicationSlot ----
EXTENDS Integers

VARIABLES state, pc, obs, owner, tok, terminal_commits, stale_commits, lock_overlap

vars == <<state, pc, obs, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Actors == {"a1", "a2"}
MaxPayload == 2
States == {"Writing", "Published", "Retired"}
AllowedTerminals == {}
ExclusiveStates == {}
Snapshots == [mode: States, payload: 0..MaxPayload]
NoSnap == [mode |-> "NONE", payload |-> -1]

PcValues == {"idle", "loaded_Open", "loaded_Read", "loaded_Retire", "loaded_ReturnLive", "loaded_ReturnOld", "loaded_Reuse"}

Init ==
  /\ state = [mode |-> "Writing", payload |-> 0]
  /\ pc = [a \in Actors |-> "idle"]
  /\ obs = [a \in Actors |-> NoSnap]
  /\ owner = "NONE"
  /\ tok = [a \in Actors |-> NoSnap]
  /\ terminal_commits = 0
  /\ stale_commits = 0
  /\ lock_overlap = FALSE

Open_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_Open"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Open_CAS(a) ==
  /\ pc[a] = "loaded_Open"
  /\ IF obs[a].mode = "Writing" /\ (obs[a].payload = 0) /\ state = obs[a]
     THEN IF TRUE
          THEN LET nextState == [mode |-> "Published", payload |-> obs[a].payload] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Writing" /\ (obs[a].payload = 0) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Read_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_Read"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Read_CAS(a) ==
  /\ pc[a] = "loaded_Read"
  /\ IF obs[a].mode = "Published" /\ (TRUE) /\ state = obs[a]
     THEN IF obs[a].payload < MaxPayload
          THEN LET nextState == [mode |-> "Published", payload |-> obs[a].payload + 1] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Published" /\ (TRUE) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Retire_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_Retire"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Retire_CAS(a) ==
  /\ pc[a] = "loaded_Retire"
  /\ IF obs[a].mode = "Published" /\ (TRUE) /\ state = obs[a]
     THEN IF TRUE
          THEN LET nextState == [mode |-> "Retired", payload |-> obs[a].payload] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Published" /\ (TRUE) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

ReturnLive_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_ReturnLive"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

ReturnLive_CAS(a) ==
  /\ pc[a] = "loaded_ReturnLive"
  /\ IF obs[a].mode = "Published" /\ (obs[a].payload > 0) /\ state = obs[a]
     THEN IF obs[a].payload > 0
          THEN LET nextState == [mode |-> "Published", payload |-> obs[a].payload - 1] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Published" /\ (obs[a].payload > 0) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

ReturnOld_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_ReturnOld"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

ReturnOld_CAS(a) ==
  /\ pc[a] = "loaded_ReturnOld"
  /\ IF obs[a].mode = "Retired" /\ (obs[a].payload > 0) /\ state = obs[a]
     THEN IF obs[a].payload > 0
          THEN LET nextState == [mode |-> "Retired", payload |-> obs[a].payload - 1] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Retired" /\ (obs[a].payload > 0) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Reuse_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_Reuse"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Reuse_CAS(a) ==
  /\ pc[a] = "loaded_Reuse"
  /\ IF obs[a].mode = "Retired" /\ (obs[a].payload = 0) /\ state = obs[a]
     THEN IF TRUE
          THEN LET nextState == [mode |-> "Writing", payload |-> obs[a].payload] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Retired" /\ (obs[a].payload = 0) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Next ==
  \/ \E a \in Actors : Open_Load(a)
  \/ \E a \in Actors : Open_CAS(a)
  \/ \E a \in Actors : Read_Load(a)
  \/ \E a \in Actors : Read_CAS(a)
  \/ \E a \in Actors : Retire_Load(a)
  \/ \E a \in Actors : Retire_CAS(a)
  \/ \E a \in Actors : ReturnLive_Load(a)
  \/ \E a \in Actors : ReturnLive_CAS(a)
  \/ \E a \in Actors : ReturnOld_Load(a)
  \/ \E a \in Actors : ReturnOld_CAS(a)
  \/ \E a \in Actors : Reuse_Load(a)
  \/ \E a \in Actors : Reuse_CAS(a)

TypeOK ==
  /\ state \in Snapshots
  /\ pc \in [Actors -> PcValues]
  /\ obs \in [Actors -> Snapshots \cup {NoSnap}]
  /\ owner \in Actors \cup {"NONE"}
  /\ tok \in [Actors -> Snapshots \cup {NoSnap}]
  /\ terminal_commits \in 0..3
  /\ stale_commits \in 0..1
  /\ lock_overlap \in BOOLEAN

TerminalIrreversible ==
  terminal_commits > 0 => state.mode \in AllowedTerminals

TerminalCommitsAtMostOnce ==
  terminal_commits <= 1

ExclusiveOwnerConsistent ==
  (state.mode \in ExclusiveStates) <=> (owner # "NONE")

NoDataRace == ~lock_overlap

NoStaleTokenCommit == stale_commits = 0

CounterNonNegative == state.payload >= 0

Spec == Init /\ [][Next]_vars
====
