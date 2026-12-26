# Build the Pal policy independently of Limited C++ itself. Both plugins
# must match the compiler that loads them.
add_library(pal_exchange_check MODULE discarded_exchange.cpp)
target_include_directories(pal_exchange_check SYSTEM PRIVATE "$<TARGET_PROPERTY:lcpp_plugin,INCLUDE_DIRECTORIES>")
target_link_libraries(pal_exchange_check PRIVATE "${CLANG_CPP}")
target_compile_features(pal_exchange_check PRIVATE cxx_std_20)
