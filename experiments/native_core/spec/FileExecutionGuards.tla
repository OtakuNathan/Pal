---- MODULE FileExecutionGuards ----
EXTENDS FileExecutionPhase, Naturals
CONSTANTS EarlyFree, LoseEffect
VARIABLES notice, noticeEvent, work, done, applied, joined, retained,
          withdrawn, freed, metadata, round
Notification == INSTANCE FileNotifyPhase WITH state <- notice, event <- noticeEvent
vars == <<state,event,notice,noticeEvent,work,done,applied,joined,retained,withdrawn,freed,metadata,round>>
InitGuard == Init /\ Notification!Init /\ work=FALSE /\ done=FALSE
  /\ applied=FALSE /\ joined=FALSE /\ retained=FALSE /\ withdrawn=FALSE
  /\ freed=FALSE /\ metadata=FALSE /\ round=0
Advance == /\ ~freed /\ Next
  /\ (CASE event'="Start" -> /\ notice="Opened" /\ ~withdrawn /\ work'=TRUE
       [] event'="Continue" -> /\ notice="Opened" /\ ~withdrawn /\ round<2 /\ round'=round+1 /\ work'=TRUE
       [] OTHER -> UNCHANGED work)
  /\ (IF event'="Continue" THEN /\ done'=FALSE /\ applied'=FALSE /\ joined'=FALSE /\ retained'=FALSE
      ELSE IF event'="Complete" /\ work THEN /\ done /\ joined'=TRUE /\ retained'=(applied /\ ~LoseEffect)
                                          /\ UNCHANGED <<done,applied>>
      ELSE UNCHANGED <<done,applied,joined,retained>>)
  /\ (IF event'="Drop" THEN withdrawn ELSE TRUE)
  /\ (IF event'="Finish" THEN metadata ELSE TRUE)
  /\ (IF event'="Complete" THEN notice="Opened" \/ state="Detached" ELSE TRUE)
  /\ (IF event'#"Continue" THEN UNCHANGED round ELSE TRUE)
  /\ (IF event'="Continue" THEN metadata'=FALSE ELSE UNCHANGED metadata)
  /\ UNCHANGED <<notice,noticeEvent,withdrawn,freed>>
NoticeAdvance == /\ ~freed /\ Notification!Next
  /\ (IF noticeEvent'="Close" THEN withdrawn ELSE TRUE)
  /\ (IF noticeEvent'="Refuse" THEN withdrawn /\ state="Queued" ELSE TRUE)
  /\ UNCHANGED <<state,event,work,done,applied,joined,retained,withdrawn,freed,metadata,round>>
\* A retained-receipt query uses the generated Ready -> Running -> Ready
\* relation, but cannot start another physical operation or erase its facts.
\* Round 3 bounds this model to one query after up to two helper continuations.
ReceiptQuery == /\ ~freed /\ ~withdrawn /\ notice="Opened" /\ round<3
  /\ Next /\ event'="Continue" /\ round'=3 /\ metadata'=FALSE
  /\ UNCHANGED <<notice,noticeEvent,work,done,applied,joined,retained,withdrawn,freed>>
PhysicalWork == /\ ~freed /\ work /\ ~done /\ done'=TRUE /\ applied' \in BOOLEAN
  /\ UNCHANGED <<state,event,notice,noticeEvent,work,joined,retained,withdrawn,freed,metadata,round>>
Withdraw == /\ ~freed /\ ~withdrawn /\ withdrawn'=TRUE
  /\ UNCHANGED <<state,event,notice,noticeEvent,work,done,applied,joined,retained,freed,metadata,round>>
Metadata == /\ ~freed /\ state="Ready" /\ ~metadata /\ metadata'=TRUE
  /\ UNCHANGED <<state,event,notice,noticeEvent,work,done,applied,joined,retained,withdrawn,freed,round>>
Free == /\ ~freed /\ withdrawn
  /\ (EarlyFree \/ (state="Done" /\ notice="Closed")) /\ freed'=TRUE
  /\ UNCHANGED <<state,event,notice,noticeEvent,work,done,applied,joined,retained,withdrawn,metadata,round>>
NextGuard == Advance \/ ReceiptQuery \/ NoticeAdvance \/ PhysicalWork \/ Withdraw \/ Metadata \/ Free
SpecGuard == InitGuard /\ [][NextGuard]_vars
PhysicalJoin == freed /\ work => joined
PollJoin == freed => notice="Closed"
KnownEffects == joined => retained=applied
MetadataBeforeAck == state="Ack" => metadata
====
