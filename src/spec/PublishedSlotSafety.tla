----------------------------- MODULE PublishedSlotSafety -----------------------------
EXTENDS Naturals, FiniteSets

CONSTANTS Slots, Readers, MaxVersion
Nil == "nil"
VARIABLES current, writer, values, revision, loaded, held, seen
vars == <<current, writer, values, revision, loaded, held, seen>>

Init == /\ current = Nil
        /\ writer = Nil
        /\ values = [s \in Slots |-> 0]
        /\ revision = 0
        /\ loaded = [r \in Readers |-> Nil]
        /\ held = [r \in Readers |-> Nil]
        /\ seen = [r \in Readers |-> 0]

\* A reader can inspect any already linked slot. The CAS can only
\* admit it while published. Retirement preserves existing credits.
Load(r,s) == /\ loaded[r] = Nil
           /\ held[r] = Nil
           /\ current # Nil
           /\ loaded' = [loaded EXCEPT ![r] = s]
           /\ UNCHANGED <<current, writer, values, revision, held, seen>>

Acquire(r) == /\ loaded[r] # Nil
              /\ held[r] = Nil
              /\ loaded[r] = current
              /\ held' = [held EXCEPT ![r] = loaded[r]]
              /\ UNCHANGED <<current, writer, values, revision, loaded, seen>>

Read(r) == /\ held[r] # Nil
           /\ held[r] # writer
           /\ seen[r] = 0
           /\ seen' = [seen EXCEPT ![r] = values[held[r]]]
           /\ UNCHANGED <<current, writer, values, revision, loaded, held>>

Return(r) == /\ held[r] # Nil
             /\ held' = [held EXCEPT ![r] = Nil]
             /\ loaded' = [loaded EXCEPT ![r] = Nil]
             /\ seen' = [seen EXCEPT ![r] = 0]
             /\ UNCHANGED <<current, writer, values, revision>>

Retry(r) == /\ loaded[r] # Nil
            /\ held[r] = Nil
            /\ loaded' = [loaded EXCEPT ![r] = Nil]
            /\ UNCHANGED <<current, writer, values, revision, held, seen>>

Claim(s) == /\ writer = Nil
            /\ s # current
            /\ \A r \in Readers : held[r] # s
            /\ revision < MaxVersion
            /\ writer' = s
            /\ UNCHANGED <<current, values, revision, loaded, held, seen>>

Write == /\ writer # Nil
         /\ writer # current
         /\ values' = [values EXCEPT ![writer] = revision + 1]
         /\ UNCHANGED <<current, writer, revision, loaded, held, seen>>

Retire == /\ current # Nil
          /\ writer # Nil
          /\ values[writer] = revision + 1
          /\ current' = Nil
          /\ UNCHANGED <<writer, values, revision, loaded, held, seen>>

Open == /\ writer # Nil
        /\ current = Nil
        /\ values[writer] = revision + 1
        /\ current' = writer
        /\ revision' = revision + 1
        /\ writer' = Nil
        /\ UNCHANGED <<values, loaded, held, seen>>

Next == \/ \E r \in Readers : (\E s \in Slots : Load(r,s)) \/ Acquire(r) \/ Read(r) \/ Return(r) \/ Retry(r)
        \/ \E s \in Slots : Claim(s)
        \/ Write \/ Retire \/ Open

Spec == Init /\ [][Next]_vars

TypeOK == /\ current \in Slots \cup {Nil}
          /\ writer \in Slots \cup {Nil}
          /\ values \in [Slots -> 0..MaxVersion]
          /\ revision \in 0..MaxVersion
          /\ loaded \in [Readers -> Slots \cup {Nil}]
          /\ held \in [Readers -> Slots \cup {Nil}]
          /\ seen \in [Readers -> 0..MaxVersion]

ReadWriteExclusive == \A r \in Readers : held[r] # Nil => held[r] # writer
Coherent == /\ current # Nil => values[current] = revision
            /\ current = Nil /\ revision # 0 => writer # Nil
            /\ \A r \in Readers : seen[r] # 0 =>
                  /\ held[r] # Nil
                  /\ values[held[r]] = seen[r]
                  /\ seen[r] <= revision

=============================================================================
