\* GENERATED from serial_number.inc -- DO NOT EDIT
\* Concurrent multi-actor single-word CAS model for SerialNumber.
\* Extend SerialNumber in a separate module for custom properties or mutants.
---- MODULE SerialNumber ----
EXTENDS Integers

VARIABLES state, pc, obs, owner, tok, terminal_commits, stale_commits, lock_overlap

vars == <<state, pc, obs, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Actors == {"a1", "a2"}
MaxPayload == 2
States == {"Even", "Odd"}
AllowedTerminals == {}
ExclusiveStates == {}
Snapshots == [mode: States, payload: 0..MaxPayload]
NoSnap == [mode |-> "NONE", payload |-> -1]

PcValues == {"idle", "loaded_NextOdd", "loaded_NextEven"}

Init ==
  /\ state = [mode |-> "Even", payload |-> 0]
  /\ pc = [a \in Actors |-> "idle"]
  /\ obs = [a \in Actors |-> NoSnap]
  /\ owner = "NONE"
  /\ tok = [a \in Actors |-> NoSnap]
  /\ terminal_commits = 0
  /\ stale_commits = 0
  /\ lock_overlap = FALSE

NextOdd_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_NextOdd"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

NextOdd_CAS(a) ==
  /\ pc[a] = "loaded_NextOdd"
  /\ IF obs[a].mode = "Even" /\ (TRUE) /\ state = obs[a]
     THEN IF TRUE
          THEN LET nextState == [mode |-> "Odd", payload |-> obs[a].payload] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Even" /\ (TRUE) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

NextEven_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_NextEven"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

NextEven_CAS(a) ==
  /\ pc[a] = "loaded_NextEven"
  /\ IF obs[a].mode = "Odd" /\ (TRUE) /\ state = obs[a]
     THEN IF obs[a].payload < MaxPayload
          THEN LET nextState == [mode |-> "Even", payload |-> obs[a].payload + 1] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Odd" /\ (TRUE) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Next ==
  \/ \E a \in Actors : NextOdd_Load(a)
  \/ \E a \in Actors : NextOdd_CAS(a)
  \/ \E a \in Actors : NextEven_Load(a)
  \/ \E a \in Actors : NextEven_CAS(a)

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
