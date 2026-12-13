---- MODULE ToolDeliverySafety ----
EXTENDS ToolDeliveryPhase
VARIABLES submitted, published, terminal, valid
vars == <<state, event, submitted, published, terminal, valid>>
Begin == Init /\ submitted = FALSE /\ published = FALSE /\ terminal = FALSE /\ valid = TRUE
Step ==
  /\ Next
  /\ submitted' = (submitted \/ event' = "StartCommit")
  /\ published' = (published \/ (state = "Committing" /\ event' = "Accept"))
  /\ terminal' = (terminal \/ event' \in {"StartAbort", "StartAck"})
  /\ valid' = (valid /\ state # "Settled" /\
      CASE event' = "StartCommit" -> ~submitted /\ ~terminal
        [] event' = "StartAck" -> published /\ ~terminal
        [] event' = "StartAbort" -> ~published /\ ~terminal /\ state # "Committing"
        [] OTHER -> state \in {"Committing", "Acknowledging", "Aborting"})
SafetySpec == Begin /\ [][Step]_vars
OrderedDelivery == valid /\ (state = "Settled" => terminal)
====
