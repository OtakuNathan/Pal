---- MODULE EmbeddingMigrationSafety ----
EXTENDS EmbeddingMigrationPhase, TLC
VARIABLES started, backup, candidate, published, configured, mirror

vars == <<state, event, started, backup, candidate, published, configured, mirror>>

Initial == Init /\ started = FALSE /\ backup = FALSE /\ candidate = FALSE /\ published = FALSE /\ configured = FALSE /\ mirror = FALSE
Backup == /\ ~started /\ ~backup
          /\ backup' = TRUE
          /\ UNCHANGED <<state, event, started, candidate, published, configured, mirror>>
Begin == /\ ~started /\ backup
         /\ started' = TRUE
         /\ UNCHANGED <<state, event, backup, candidate, published, configured, mirror>>
SyncMirror == /\ started /\ ~mirror
              /\ mirror' = TRUE
              /\ UNCHANGED <<state, event, started, backup, candidate, published, configured>>

Guard(e) ==
    CASE e \in {"Candidate", "Pin", "Rebuild", "Progress", "Verify"} -> ~published
     [] e = "Published" -> published
     [] e = "Finish" -> published /\ configured
     [] e = "Note" -> TRUE
     [] OTHER -> FALSE

CommitHead(e) == /\ started /\ backup /\ mirror
                 /\ Guard(e)
                 /\ Next /\ event' = e
                 /\ candidate' = (candidate \/ e = "Candidate")
                 /\ mirror' = FALSE
                 /\ UNCHANGED <<started, backup, published, configured>>

PublishEffect == /\ started /\ backup /\ mirror /\ candidate
                 /\ state = "Publishing" /\ ~published
                 /\ published' = TRUE
                 /\ UNCHANGED <<state, event, started, backup, candidate, configured, mirror>>
ConfigEffect == /\ started /\ backup /\ mirror /\ published
                /\ state = "Configuring" /\ ~configured
                /\ configured' = TRUE
                /\ UNCHANGED <<state, event, started, backup, candidate, published, mirror>>

Step == Backup \/ Begin \/ SyncMirror \/ PublishEffect \/ ConfigEffect
        \/ \E e \in Events : CommitHead(e)

JournalTypeOK == TypeOK /\ started \in BOOLEAN /\ backup \in BOOLEAN
                 /\ candidate \in BOOLEAN /\ published \in BOOLEAN /\ configured \in BOOLEAN /\ mirror \in BOOLEAN
HeadHasBackup == started => backup
CandidateIdentity == started => ((state = "Creating") <=> ~candidate)
PublicationHasCandidate == published => candidate
ConfigurationNeedsPublication == state \in {"Configuring", "Completed"} => published
CompletionProved == state = "Completed" => configured /\ published
ConfigurationEffectAtPublication == configured => published
JournalSpec == Initial /\ [][Step]_vars
====
