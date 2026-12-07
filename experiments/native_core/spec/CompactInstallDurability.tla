---- MODULE CompactInstallDurability ----
EXTENDS CompactRunPhase
VARIABLES table, tableEvent, cut, cutEvent, archive, archiveEvent,
          journal, journalEvent, current, staged, witness, metadata, durable

Table == INSTANCE TurnPublication WITH state <- table, event <- tableEvent
Cut == INSTANCE HistoryCutTxn WITH state <- cut, event <- cutEvent
Archive == INSTANCE ResidentJournalSlot WITH state <- archive, event <- archiveEvent
Journal == INSTANCE ResidentJournalSlot WITH state <- journal, event <- journalEvent

(* Abstract one native closed-source candidate, its exact identity guard,
   successful archive receipt and one resident checkpoint. The generated
   relations supply all lifecycle edges. A separate runtime obligation is
   checking the full cut/record/header/candidate and storage evidence. *)
Vars == <<state,event,table,tableEvent,cut,cutEvent,archive,archiveEvent,
          journal,journalEvent,current,staged,witness,metadata,durable>>

Start ==
  /\ Init /\ Table!Init /\ Cut!Init /\ Archive!Init /\ Journal!Init
  /\ current = TRUE /\ staged = FALSE /\ witness = FALSE
  /\ metadata = FALSE /\ durable = FALSE

RunStep ==
  /\ Next /\ event' # "Commit"
  /\ UNCHANGED <<table,tableEvent,cut,cutEvent,archive,archiveEvent,
                 journal,journalEvent,current,staged,witness,metadata,durable>>

Invalidate ==
  /\ state # "Committed" /\ current
  /\ current' = FALSE
  /\ UNCHANGED <<state,event,table,tableEvent,cut,cutEvent,archive,archiveEvent,
                 journal,journalEvent,staged,witness,metadata,durable>>

ArchiveAdmit ==
  /\ state = "Ready" /\ current /\ journal = "Idle"
  /\ Archive!Next /\ archiveEvent' = "Admit"
  /\ staged' = FALSE
  /\ UNCHANGED <<state,event,table,tableEvent,cut,cutEvent,journal,journalEvent,
                 current,witness,metadata,durable>>

ArchiveJoin ==
  /\ Archive!Next /\ archiveEvent' = "Join"
  /\ staged' \in BOOLEAN
  /\ UNCHANGED <<state,event,table,tableEvent,cut,cutEvent,journal,journalEvent,
                 current,witness,metadata,durable>>

Prepare ==
  /\ state = "Ready" /\ table = "Prepared" /\ current /\ staged
  /\ archive = "Idle" /\ journal = "Idle"
  /\ Cut!Next /\ cutEvent' = "Prepare"
  /\ UNCHANGED <<state,event,table,tableEvent,archive,archiveEvent,
                 journal,journalEvent,current,staged,witness,metadata,durable>>

Abort ==
  /\ Cut!Next /\ cutEvent' = "Abort"
  /\ Table!Next /\ tableEvent' = "Discard"
  /\ UNCHANGED <<state,event,archive,archiveEvent,journal,journalEvent,
                 current,staged,witness,metadata,durable>>

Install ==
  /\ current /\ staged /\ archive = "Idle" /\ journal = "Idle"
  /\ Table!Next /\ tableEvent' = "Publish"
  /\ Cut!Next /\ cutEvent' = "Publish"
  /\ Next /\ event' = "Commit"
  /\ witness' = staged /\ staged' = FALSE /\ metadata' = TRUE
  /\ UNCHANGED <<archive,archiveEvent,journal,journalEvent,current,durable>>

SaveAdmit ==
  /\ metadata /\ ~durable /\ archive = "Idle"
  /\ Journal!Next /\ journalEvent' = "Admit"
  /\ UNCHANGED <<state,event,table,tableEvent,cut,cutEvent,archive,archiveEvent,
                 current,staged,witness,metadata,durable>>

SaveJoin ==
  /\ Journal!Next /\ journalEvent' = "Join"
  /\ durable' \in BOOLEAN
  /\ UNCHANGED <<state,event,table,tableEvent,cut,cutEvent,archive,archiveEvent,
                 current,staged,witness,metadata>>

Step == RunStep \/ Invalidate \/ ArchiveAdmit \/ ArchiveJoin \/ Prepare \/ Abort
        \/ Install \/ SaveAdmit \/ SaveJoin
SafetySpec == Start /\ [][Step]_Vars

ArchiveBeforeInstall == metadata => witness
AtomicInstall == (table = "Published") = metadata /\ (state = "Committed") = metadata
ExactSource == metadata => current
DurableAfterInstall == durable => metadata
StorageExclusion == ~(archive = "Running" /\ journal = "Running")
====
