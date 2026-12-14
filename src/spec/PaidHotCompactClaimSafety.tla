---- MODULE PaidHotCompactClaimSafety ----
EXTENDS Naturals
VARIABLES a,ae,h,he,renewed,due,current,live,enabled,prepared,claimed,proof,
          bookLive,consumed,submissions,atSubmit,joined,released
vars == <<a,ae,h,he,renewed,due,current,live,enabled,prepared,claimed,proof,
          bookLive,consumed,submissions,atSubmit,joined,released>>
A == INSTANCE ModelKeepaliveAccountPhase WITH state <- a, event <- ae
H == INSTANCE ModelHostStreamPhase WITH state <- h, event <- he

Init == /\ A!Init /\ H!Init
        /\ renewed=FALSE /\ due=FALSE /\ current=TRUE /\ live=TRUE /\ enabled=TRUE
        /\ prepared=FALSE /\ claimed=FALSE /\ proof=FALSE /\ bookLive=TRUE /\ consumed=FALSE
        /\ submissions=0 /\ atSubmit=FALSE /\ joined=FALSE /\ released=FALSE

BeginRenew == /\ ~renewed /\ current /\ live /\ enabled /\ A!Next /\ ae'="Begin"
              /\ UNCHANGED <<h,he,renewed,due,current,live,enabled,prepared,claimed,proof,bookLive,consumed,submissions,atSubmit,joined,released>>
ConfirmRenew == /\ A!Next /\ ae'="Renew" /\ renewed'=TRUE
                /\ UNCHANGED <<h,he,due,current,live,enabled,prepared,claimed,proof,bookLive,consumed,submissions,atSubmit,joined,released>>
BecomeDue == /\ renewed /\ ~due /\ due'=TRUE
             /\ UNCHANGED <<a,ae,h,he,renewed,current,live,enabled,prepared,claimed,proof,bookLive,consumed,submissions,atSubmit,joined,released>>
Expire == /\ live /\ live'=FALSE
          /\ UNCHANGED <<a,ae,h,he,renewed,due,current,enabled,prepared,claimed,proof,bookLive,consumed,submissions,atSubmit,joined,released>>
Replace == /\ current /\ current'=FALSE
           /\ UNCHANGED <<a,ae,h,he,renewed,due,live,enabled,prepared,claimed,proof,bookLive,consumed,submissions,atSubmit,joined,released>>
Disable == /\ enabled /\ enabled'=FALSE
           /\ UNCHANGED <<a,ae,h,he,renewed,due,current,live,prepared,claimed,proof,bookLive,consumed,submissions,atSubmit,joined,released>>
Preflight == /\ ~prepared /\ a="Idle" /\ renewed /\ due /\ current /\ live /\ enabled /\ bookLive
             /\ prepared'=TRUE
             /\ UNCHANGED <<a,ae,h,he,renewed,due,current,live,enabled,claimed,proof,bookLive,consumed,submissions,atSubmit,joined,released>>
Claim == /\ prepared /\ ~claimed /\ current /\ live /\ enabled /\ bookLive
         /\ A!Next /\ ae'="Claim" /\ claimed'=TRUE
         /\ UNCHANGED <<h,he,renewed,due,current,live,enabled,prepared,proof,bookLive,consumed,submissions,atSubmit,joined,released>>
ShapeProof == /\ claimed /\ H!Next /\ he'="Publish" /\ proof'=TRUE
              /\ UNCHANGED <<a,ae,renewed,due,current,live,enabled,prepared,claimed,bookLive,consumed,submissions,atSubmit,joined,released>>
ShapeRefusal == /\ claimed /\ H!Next /\ he'="Refuse" /\ bookLive'=FALSE
                /\ UNCHANGED <<a,ae,renewed,due,current,live,enabled,prepared,claimed,proof,consumed,submissions,atSubmit,joined,released>>
JoinRefusedCarrier == /\ claimed /\ ~proof /\ h="Closed" /\ ~joined
                      /\ joined'=TRUE
                      /\ UNCHANGED <<a,ae,h,he,renewed,due,current,live,enabled,prepared,claimed,proof,bookLive,consumed,submissions,atSubmit,released>>

CancelClaim == /\ claimed /\ proof /\ h="Open" /\ bookLive /\ ~consumed
               /\ bookLive'=FALSE
               /\ UNCHANGED <<a,ae,h,he,renewed,due,current,live,enabled,prepared,claimed,proof,consumed,submissions,atSubmit,joined,released>>

Submit == /\ claimed /\ proof /\ bookLive /\ ~consumed
          /\ current /\ live /\ enabled
          /\ A!Next /\ ae'="Consume" /\ H!Next /\ he'="BeginPull"
          /\ bookLive'=FALSE /\ consumed'=TRUE
          /\ submissions'=submissions+1
          /\ atSubmit'=(current /\ live /\ enabled /\ bookLive)
          /\ UNCHANGED <<renewed,due,current,live,enabled,prepared,claimed,proof,joined,released>>
RefusePull == /\ claimed /\ proof /\ ~consumed
              /\ ~(current /\ live /\ enabled /\ bookLive)
              /\ H!Next /\ he'="BeginPull" /\ bookLive'=FALSE
              /\ UNCHANGED <<a,ae,renewed,due,current,live,enabled,prepared,claimed,proof,consumed,submissions,atSubmit,joined,released>>
JoinPull == /\ H!Next /\ he'="PullJoined"
            /\ UNCHANGED <<a,ae,renewed,due,current,live,enabled,prepared,claimed,proof,bookLive,consumed,submissions,atSubmit,joined,released>>
Close == /\ H!Next /\ he'="BeginClose" /\ bookLive'=FALSE
         /\ UNCHANGED <<a,ae,renewed,due,current,live,enabled,prepared,claimed,proof,consumed,submissions,atSubmit,joined,released>>
JoinClose == /\ H!Next /\ he'="Join" /\ joined'=TRUE
             /\ UNCHANGED <<a,ae,renewed,due,current,live,enabled,prepared,claimed,proof,bookLive,consumed,submissions,atSubmit,released>>
Release == /\ ~released /\ joined /\ h="Closed" /\ released'=TRUE
           /\ UNCHANGED <<a,ae,h,he,renewed,due,current,live,enabled,prepared,claimed,proof,bookLive,consumed,submissions,atSubmit,joined>>

Next == BeginRenew \/ ConfirmRenew \/ BecomeDue \/ Expire \/ Replace \/ Disable \/ Preflight \/ Claim
        \/ ShapeProof \/ ShapeRefusal \/ JoinRefusedCarrier \/ CancelClaim \/ Submit \/ RefusePull \/ JoinPull \/ Close \/ JoinClose \/ Release
Spec == Init /\ [][Next]_vars
TypeOK == /\ A!TypeOK /\ H!TypeOK /\ submissions \in Nat
          /\ \A v \in {renewed,due,current,live,enabled,prepared,claimed,proof,bookLive,consumed,atSubmit,joined,released}: v \in BOOLEAN
ReadOnlyPreparation == prepared /\ ~claimed => (a="Idle" /\ h="Prepared" /\ submissions=0)
ClaimAfterRenewal == claimed => (prepared /\ renewed /\ due)
SubmissionAuthority == submissions>0 => (claimed /\ proof /\ consumed /\ a="Consumed" /\ ~bookLive)
OneSubmission == submissions<=1
LiveAtSubmission == submissions>0 => atSubmit
ReleaseAfterJoin == released => (joined /\ h="Closed" /\ ~bookLive)
====
