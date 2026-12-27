---- MODULE ToolCompletionSafety ----
EXTENDS ToolCompletion

\* The second distinct participant must win the wake. Repetition of the
\* same operation cannot replace a missing receipt or submission.
Submitted(s) == s.mode \in {"Submitted", "Sending", "Returned"}
Replied(s) == s.mode \in {"Replied", "Sending", "Returned"}
Joined(s) == Submitted(s) /\ Replied(s)
WakeStep ==
  /\ ~Submitted(state) => Submitted(state') \/ Replied(state')
  /\ Submitted(state) => Submitted(state')
  /\ Replied(state) => Replied(state')
  /\ ~(~Submitted(state) /\ ~Replied(state) /\ Joined(state'))
  /\ (state'.mode = "Sending") => (Submitted(state) # Replied(state))
  /\ (state'.mode = "Returned") => (state.mode = "Sending")
  /\ Joined(state) => (state'.mode = "Returned")
  /\ state.mode # "Returned"

\* Observe which generated CAS actually won, including a racing loser
\* that reloads the word. Each successful arrival claims its own side.
Committed(op) ==
  \E a \in Actors : pc[a] = op /\ pc'[a] = "idle" /\ state' # state
ReceiptStep ==
  /\ ((~Submitted(state) /\ Submitted(state')) <=> (Committed("loaded_Submit") \/ Committed("loaded_SubmitAfterReply")))
  /\ ((~Replied(state) /\ Replied(state')) <=> (Committed("loaded_Reply") \/ Committed("loaded_ReplyAfterSubmit")))
  /\ ((state'.mode = "Returned") <=> Committed("loaded_SendReturned"))
Order == [][WakeStep /\ ReceiptStep]_state
====
