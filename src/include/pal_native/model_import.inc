BEGIN_CLASS(pal_model_service)
#define PAL_MODEL_RPC(Name,Result,Argument,Mode) BEGIN_MEMBER_CALLABLE_GROUP(Name) DECL_MEMBER_FUNCTION(Result,Argument) END_MEMBER_CALLABLE_GROUP
#include "pal_native/model_service.def"
#undef PAL_MODEL_RPC
END_CLASS
