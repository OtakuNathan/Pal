---- MODULE CompactPhysicalJoinSafety ----
EXTENDS CompactAdmissionPhase, Naturals

\* Product of the generated compact relation and a bounded physical-carrier
\* ownership view. Semantic receipt and physical join are distinct effects.
VARIABLES carrier, stage, terminal, retired, published, abandoned, submissions
vars == <<state,event,carrier,stage,terminal,retired,published,abandoned,submissions>>
NoCarrier == "NONE"
PhysicalStages == {"Source","PendingCount","Submit","Successor"}

InitJoined ==
  /\ Init
  /\ carrier=0 /\ stage=NoCarrier /\ terminal=FALSE
  /\ retired=FALSE /\ published=FALSE /\ abandoned=FALSE /\ submissions=0

Open ==
  /\ ~retired /\ carrier=0 /\ ~abandoned /\ state \in PhysicalStages
  /\ carrier'=1 /\ stage'=state /\ terminal'=FALSE
  /\ submissions' = IF state="Submit" THEN submissions+1 ELSE submissions
  /\ UNCHANGED <<state,event,retired,published,abandoned>>

Receive ==
  /\ ~retired /\ carrier=1 /\ ~terminal /\ state=stage
  /\ Next
  /\ event' \in CASE state="Source" -> {"PreparePending","AllowDescribe","Reject"}
                    [] state="PendingCount" -> {"AllowDescribe","Reject"}
                    [] state="Submit" -> {"Submitted"}
                    [] OTHER -> {"CheckSuccessor","Reject"}
  /\ terminal'=TRUE
  /\ UNCHANGED <<carrier,stage,retired,published,abandoned,submissions>>

Join ==
  /\ carrier=1
  /\ carrier'=0 /\ stage'=NoCarrier /\ terminal'=FALSE
  /\ abandoned'=(abandoned \/ ~terminal)
  /\ UNCHANGED <<state,event,retired,published,submissions>>

Control ==
  /\ ~retired /\ carrier=0
  /\ ~abandoned /\ state \in {"Pending","Describe","Binding"}
  /\ Next
  /\ published'=(published \/ event'="Accept")
  /\ retired'=(retired \/ event'="Accept")
  /\ UNCHANGED <<carrier,stage,terminal,abandoned,submissions>>

Finish ==
  /\ ~retired /\ carrier=0
  /\ IF state \in AllowedTerminals THEN UNCHANGED <<state,event>>
       ELSE /\ Next /\ event'="Reject"
  /\ retired'=TRUE
  /\ UNCHANGED <<carrier,stage,terminal,published,abandoned,submissions>>

SpecJoined == InitJoined /\ [][Open \/ Receive \/ Join \/ Control \/ Finish]_vars
PhysicalExact == (carrier=0 => stage=NoCarrier /\ ~terminal) /\ (carrier=1 => stage \in PhysicalStages)
NoUnjoinedRetire == retired => carrier=0
NoUnjoinedPublication == published => carrier=0 /\ retired /\ state="Complete"
NoDuplicateSubmission == submissions <= 1
====
