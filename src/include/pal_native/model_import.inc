// The same .def drives the operations table and the checked Portal projection.
#define PAL_MODEL_RPC(Name,Result,Argument,Mode) lane::Invocation<Result> Name(Argument arg) { return prepare<Result>(transfer::move(arg)); }
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
