// Phase relation of the resident turn state machine.
//
// This file is the single source of the relation: the kernel's transition lookup and
// the TLA+ module under spec/ are both rendered from it. The production relation lives
// in python/pal/core/scheduling.py (PHASE_TRANSITIONS); a change there is a change here,
// never a silently different table in C++.
//
// Every (state, event) pair that is not declared below has no successor. effect
// completion is not a phase event: it is listed so the generated State/Event space
// matches the kernel's reduction vocabulary, and it deliberately has no edge.

BEGIN_MACHINE(ResidentPhase)
  STATE(Idle)
  STATE(Running)
  STATE(Finalizing)

  EVENT(Admit)
  EVENT(ProgramFinished)
  EVENT(Cancel)
  EVENT(TaskFinished)
  EVENT(EffectCompletion)

  INIT(Idle)

  // admission opens the only running phase
  ON(Idle,       Admit,           Running)

  // finish and cancel enter finalizing and stay there
  ON(Running,    ProgramFinished, Finalizing)
  ON(Running,    Cancel,          Finalizing)
  ON(Finalizing, ProgramFinished, Finalizing)
  ON(Finalizing, Cancel,          Finalizing)

  // only the matching joined task receipt returns the machine to idle
  ON(Finalizing, TaskFinished,    Idle)
END_MACHINE
