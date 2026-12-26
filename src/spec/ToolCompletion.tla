\* GENERATED from tool_completion.inc -- DO NOT EDIT
\* Concurrent multi-actor single-word CAS model for ToolCompletion.
\* Extend ToolCompletion in a separate module for custom properties or mutants.
---- MODULE ToolCompletion ----
EXTENDS Integers

VARIABLES state, pc, obs, owner, tok, terminal_commits, stale_commits, lock_overlap

vars == <<state, pc, obs, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Actors == {"a1", "a2"}
MaxPayload == 0
States == {"Pending", "Submitted", "Replied", "Sending", "Returned"}
AllowedTerminals == {"Returned"}
ExclusiveStates == {}
Snapshots == [mode: States, payload: 0..MaxPayload]
NoSnap == [mode |-> "NONE", payload |-> -1]

PcValues == {"idle", "loaded_Submit", "loaded_Reply", "loaded_SubmitAfterReply", "loaded_ReplyAfterSubmit", "loaded_SendReturned"}

Init ==
  /\ state = [mode |-> "Pending", payload |-> 0]
  /\ pc = [a \in Actors |-> "idle"]
  /\ obs = [a \in Actors |-> NoSnap]
  /\ owner = "NONE"
  /\ tok = [a \in Actors |-> NoSnap]
  /\ terminal_commits = 0
  /\ stale_commits = 0
  /\ lock_overlap = FALSE

Submit_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_Submit"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Submit_CAS(a) ==
  /\ pc[a] = "loaded_Submit"
  /\ IF obs[a].mode = "Pending" /\ (TRUE) /\ state = obs[a]
     THEN IF TRUE
          THEN LET nextState == [mode |-> "Submitted", payload |-> obs[a].payload] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Pending" /\ (TRUE) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Reply_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_Reply"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Reply_CAS(a) ==
  /\ pc[a] = "loaded_Reply"
  /\ IF obs[a].mode = "Pending" /\ (TRUE) /\ state = obs[a]
     THEN IF TRUE
          THEN LET nextState == [mode |-> "Replied", payload |-> obs[a].payload] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Pending" /\ (TRUE) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

SubmitAfterReply_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_SubmitAfterReply"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

SubmitAfterReply_CAS(a) ==
  /\ pc[a] = "loaded_SubmitAfterReply"
  /\ IF obs[a].mode = "Replied" /\ (TRUE) /\ state = obs[a]
     THEN IF TRUE
          THEN LET nextState == [mode |-> "Sending", payload |-> obs[a].payload] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Replied" /\ (TRUE) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

ReplyAfterSubmit_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_ReplyAfterSubmit"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

ReplyAfterSubmit_CAS(a) ==
  /\ pc[a] = "loaded_ReplyAfterSubmit"
  /\ IF obs[a].mode = "Submitted" /\ (TRUE) /\ state = obs[a]
     THEN IF TRUE
          THEN LET nextState == [mode |-> "Sending", payload |-> obs[a].payload] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Submitted" /\ (TRUE) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

SendReturned_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_SendReturned"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

SendReturned_CAS(a) ==
  /\ pc[a] = "loaded_SendReturned"
  /\ IF obs[a].mode = "Sending" /\ (TRUE) /\ state = obs[a]
     THEN IF TRUE
          THEN LET nextState == [mode |-> "Returned", payload |-> obs[a].payload] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ terminal_commits' = terminal_commits + 1
               /\ lock_overlap' = (lock_overlap \/ owner # "NONE")
               /\ UNCHANGED <<owner, tok, stale_commits>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Sending" /\ (TRUE) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Next ==
  \/ \E a \in Actors : Submit_Load(a)
  \/ \E a \in Actors : Submit_CAS(a)
  \/ \E a \in Actors : Reply_Load(a)
  \/ \E a \in Actors : Reply_CAS(a)
  \/ \E a \in Actors : SubmitAfterReply_Load(a)
  \/ \E a \in Actors : SubmitAfterReply_CAS(a)
  \/ \E a \in Actors : ReplyAfterSubmit_Load(a)
  \/ \E a \in Actors : ReplyAfterSubmit_CAS(a)
  \/ \E a \in Actors : SendReturned_Load(a)
  \/ \E a \in Actors : SendReturned_CAS(a)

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

Spec == Init /\ [][Next]_vars
====
