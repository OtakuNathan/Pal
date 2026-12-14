---- MODULE PaidHotDialogueSafety ----
EXTENDS DialoguePhase
VARIABLES started,cancelled,opened,pulled,pullAfterCancel,terminal,joined,archived,installed,saved,reconciled
vars == <<state,event,started,cancelled,opened,pulled,pullAfterCancel,terminal,joined,archived,installed,saved,reconciled>>

SafetyInit == /\ Init /\ started=FALSE /\ cancelled=FALSE /\ opened=FALSE /\ pulled=FALSE
              /\ pullAfterCancel=FALSE /\ terminal=FALSE /\ joined=FALSE /\ archived=FALSE
              /\ installed=FALSE /\ saved=FALSE /\ reconciled=FALSE
Keep == UNCHANGED <<started,cancelled,opened,pulled,pullAfterCancel,terminal,joined,archived,installed,saved,reconciled>>
Boot == /\ Next /\ event' \in {"Restore","Restored"} /\ Keep
Bind == /\ ~started /\ Next /\ event'="BindCompact" /\ started'=TRUE
        /\ UNCHANGED <<cancelled,opened,pulled,pullAfterCancel,terminal,joined,archived,installed,saved,reconciled>>
Cancel == /\ started /\ ~cancelled
          /\ state \in {"CompactBinding","CompactPreparing","CompactOpening","CompactObserving","CompactJoining"}
          /\ cancelled'=TRUE
          /\ UNCHANGED <<state,event,started,opened,pulled,pullAfterCancel,terminal,joined,archived,installed,saved,reconciled>>
Prepare == /\ ~cancelled /\ Next /\ event'="MeasureCompact" /\ Keep
Open == /\ ~cancelled /\ Next /\ event'="OpenCompact" /\ opened'=TRUE
        /\ UNCHANGED <<started,cancelled,pulled,pullAfterCancel,terminal,joined,archived,installed,saved,reconciled>>
Observe == /\ ~cancelled /\ ~terminal /\ Next /\ event'="ObserveCompact"
           /\ pulled'=TRUE /\ pullAfterCancel'=cancelled
           /\ UNCHANGED <<started,cancelled,opened,terminal,joined,archived,installed,saved,reconciled>>
Terminal == /\ state="CompactObserving" /\ pulled /\ ~terminal /\ terminal'=TRUE
            /\ UNCHANGED <<state,event,started,cancelled,opened,pulled,pullAfterCancel,joined,archived,installed,saved,reconciled>>
Join == /\ opened /\ (terminal \/ cancelled)
        /\ Next /\ event'="JoinCompact" /\ Keep
TakeJoin == /\ state="CompactJoining" /\ ~joined /\ joined'=TRUE
            /\ UNCHANGED <<state,event,started,cancelled,opened,pulled,pullAfterCancel,terminal,archived,installed,saved,reconciled>>
Archive == /\ joined /\ terminal /\ ~cancelled /\ Next /\ event'="ArchiveCompact" /\ archived'=TRUE
           /\ UNCHANGED <<started,cancelled,opened,pulled,pullAfterCancel,terminal,joined,installed,saved,reconciled>>
Save == /\ archived /\ Next /\ event'="SaveCompact" /\ installed'=TRUE
        /\ UNCHANGED <<started,cancelled,opened,pulled,pullAfterCancel,terminal,joined,archived,saved,reconciled>>
Reconcile == /\ installed /\ Next /\ event'="ReconcileCompact" /\ saved'=TRUE
             /\ UNCHANGED <<started,cancelled,opened,pulled,pullAfterCancel,terminal,joined,archived,installed,reconciled>>
TakeReconcile == /\ state="CompactReconciling" /\ ~reconciled /\ reconciled'=TRUE
                 /\ UNCHANGED <<state,event,started,cancelled,opened,pulled,pullAfterCancel,terminal,joined,archived,installed,saved>>
Finish == /\ started /\ Next /\ event'="Finish"
          /\ (~opened \/ joined)
          /\ (state="CompactReconciling" => reconciled)
          /\ Keep
SafetyNext == Boot \/ Bind \/ Cancel \/ Prepare \/ Open \/ Observe \/ Terminal \/ Join \/ TakeJoin
              \/ Archive \/ Save \/ Reconcile \/ TakeReconcile \/ Finish
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
NoPullAfterCancel == ~pullAfterCancel
NoCancelledArchive == cancelled => ~archived
NoReadyBeforeJoin == (started /\ state="Ready" /\ opened) => joined
InstalledAfterJoin == installed => joined /\ archived /\ terminal
NoReadyBeforeDurability == (state="Ready" /\ installed) => saved /\ reconciled
====
