---- MODULE LocalChannelCompositionSafety ----
EXTENDS Naturals
\* A single actual listener generation, outside the abstract endpoint
\* registry. Logical edges come from the generated ChannelHubPhase.
\* Physical and delivery receipt facts are abstract inputs to the adapter;
\* this is a guard model, not a proof of OS handle or C++ payload behavior.
VARIABLES life, event, physical, registered, published, intent, pending, retired, closing, last
H == INSTANCE ChannelHubPhase WITH state <- life, event <- event
vars == <<life,event,physical,registered,published,intent,pending,retired,closing,last>>
Init ==
    /\ H!Init
    /\ physical="fresh" /\ registered=FALSE /\ published=FALSE /\ intent=FALSE /\ pending=FALSE /\ retired=FALSE /\ closing=FALSE /\ last="init"
Discover ==
    /\ physical="fresh" /\ ~retired /\ ~closing
    /\ H!Next /\ event'="Discover"
    /\ last'="discover" /\ UNCHANGED <<physical,registered,published,intent,pending,retired,closing>>
Begin ==
    /\ ((~closing /\ life="Discovered") \/ (closing /\ registered /\ ~published /\ ~intent /\ life="Attached"))
    /\ H!Next /\ event'="BeginTransition"
    /\ last'="begin" /\ UNCHANGED <<physical,registered,published,intent,pending,retired,closing>>
Setup ==
    /\ ~closing
    /\ life="Transitioning" /\ physical="fresh" /\ ~registered
    /\ physical' \in {"ready","setup_failed"}
    /\ last'="setup" /\ UNCHANGED <<life,event,registered,published,intent,pending,retired,closing>>
Register ==
    /\ ~closing
    /\ physical="ready" /\ ~registered
    /\ H!Next /\ event'="RegisterTransport"
    /\ registered'=TRUE /\ last'="register"
    /\ UNCHANGED <<physical,published,intent,pending,retired,closing>>
Intent ==
    /\ ~closing
    /\ life="Transitioning" /\ registered /\ ~intent /\ ~published
    /\ H!Next /\ event'="RequestPublish"
    /\ intent'=TRUE /\ last'="intent"
    /\ UNCHANGED <<physical,registered,published,pending,retired,closing>>
Drain ==
    /\ ~closing
    /\ registered /\ intent
    /\ H!Next /\ event'="BeginDrain"
    /\ last'="drain" /\ UNCHANGED <<physical,registered,published,intent,pending,retired,closing>>
Publish ==
    /\ ~closing
    /\ registered /\ intent /\ ~pending
    /\ H!Next /\ event'="DrainComplete"
    /\ published'=TRUE /\ last'="publish"
    /\ UNCHANGED <<physical,registered,intent,pending,retired,closing>>
Admit ==
    /\ ~closing
    /\ published /\ physical="ready" /\ ~pending
    /\ pending'=TRUE /\ last'="admit"
    /\ UNCHANGED <<life,event,physical,registered,published,intent,retired,closing>>
Settle ==
    /\ pending /\ physical="ready"
    /\ pending'=FALSE /\ last'="settle"
    /\ UNCHANGED <<life,event,physical,registered,published,intent,retired,closing>>
BeginClose ==
    /\ ~closing /\ ~retired
    /\ closing'=TRUE /\ last'="close"
    /\ UNCHANGED <<life,event,physical,registered,published,intent,pending,retired>>
Withdraw ==
    /\ closing
    /\ (published \/ intent)
    /\ H!Next /\ event'="Withdraw"
    /\ published'=FALSE /\ intent'=FALSE /\ last'="withdraw"
    /\ UNCHANGED <<physical,registered,pending,retired,closing>>
Join ==
    /\ closing
    /\ ~published /\ ~intent
    /\ physical \in {"fresh","ready","setup_failed"}
    /\ (~registered \/ life="Transitioning")
    /\ physical' \in {"joined","close_failed"}
    /\ (physical'="joined" => ~pending)
    /\ last'="join" /\ UNCHANGED <<life,event,registered,published,intent,pending,retired,closing>>
Failed ==
    /\ physical \in {"setup_failed","close_failed"} /\ life="Transitioning"
    /\ H!Next /\ event'="TransitionFailed"
    /\ last'="failed" /\ UNCHANGED <<physical,registered,published,intent,pending,retired,closing>>
Detach ==
    /\ closing
    /\ physical="joined" /\ registered
    /\ H!Next /\ event'="TransportRemoved"
    /\ registered'=FALSE /\ last'="detach"
    /\ UNCHANGED <<physical,published,intent,pending,retired,closing>>
BeginRemove ==
    /\ closing
    /\ physical="joined" /\ ~registered /\ ~published /\ ~intent
    /\ H!Next /\ event'="BeginRemove"
    /\ last'="remove" /\ UNCHANGED <<physical,registered,published,intent,pending,retired,closing>>
Retire ==
    /\ closing
    /\ H!Next /\ event'="RemoveComplete"
    /\ retired'=TRUE /\ last'="retire"
    /\ UNCHANGED <<physical,registered,published,intent,pending,closing>>
Next == Discover \/ Begin \/ Setup \/ Register \/ Intent \/ Drain \/ Publish \/ Admit \/ Settle \/ BeginClose \/ Withdraw \/ Join \/ Failed \/ Detach \/ BeginRemove \/ Retire
Spec == Init /\ [][Next]_vars
PublishedReady == published => life="Attached" /\ physical="ready" /\ registered /\ intent /\ ~retired
NoPrematureAdmission == last="admit" => published /\ physical="ready" /\ registered
CleanJoin == physical="joined" => ~pending
RetirementJoined == retired => physical="joined" /\ ~registered /\ ~published /\ ~pending
FailedNotPublished == physical="close_failed" => ~published /\ ~retired
====
