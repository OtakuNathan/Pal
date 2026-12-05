--------------------------- MODULE BlockingReplyOwnership ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS Slots, Epochs
VARIABLES free, held, permits, publishing, ready, used
vars == <<free, held, permits, publishing, ready, used>>
Tokens == Slots \X Epochs
SlotTokens(s) == {t \in Tokens : t[1] = s}

Init == /\ free = Slots
        /\ held = {}
        /\ permits = {}
        /\ publishing = {}
        /\ ready = {}
        /\ used = {}

Reserve(t) == /\ t[1] \in free
              /\ t \notin used
              /\ free' = free \ {t[1]}
              /\ held' = held \cup {t}
              /\ permits' = permits \cup {t}
              /\ used' = used \cup {t}
              /\ UNCHANGED <<publishing, ready>>

BeginPublish(t) == /\ t \in permits
                   /\ permits' = permits \ {t}
                   /\ publishing' = publishing \cup {t}
                   /\ UNCHANGED <<free, held, ready, used>>

Publish(t) == /\ t \in publishing
              /\ publishing' = publishing \ {t}
              /\ ready' = ready \cup {t}
              /\ UNCHANGED <<free, held, permits, used>>

Refuse(t) == /\ t \in permits
             /\ permits' = permits \ {t}
             /\ held' = held \ {t}
             /\ free' = free \cup {t[1]}
             /\ UNCHANGED <<publishing, ready, used>>

Take(t) == /\ t \in ready
           /\ ready' = ready \ {t}
           /\ held' = held \ {t}
           /\ free' = free \cup {t[1]}
           /\ UNCHANGED <<permits, publishing, used>>

Next == \E t \in Tokens : Reserve(t) \/ BeginPublish(t) \/ Publish(t) \/ Refuse(t) \/ Take(t)
Spec == Init /\ [][Next]_vars

TypeOK == /\ free \subseteq Slots
          /\ held \subseteq Tokens
          /\ permits \subseteq Tokens
          /\ publishing \subseteq Tokens
          /\ ready \subseteq Tokens
          /\ used \subseteq Tokens

OneOwner == /\ held = permits \cup publishing \cup ready
            /\ permits \cap publishing = {}
            /\ permits \cap ready = {}
            /\ publishing \cap ready = {}
            /\ \A s \in Slots :
                 IF s \in free THEN held \cap SlotTokens(s) = {}
                 ELSE Cardinality(held \cap SlotTokens(s)) = 1

ExactAuthority == /\ held \subseteq used
                  /\ ready \subseteq held
                  /\ publishing \subseteq held

=============================================================================
