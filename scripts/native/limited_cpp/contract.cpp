// Clang -verify checks the actual plugin before a strict build. This file
// contributes no code to the resident.
#include <utility>

struct Value {
  int x;
};
struct Other {
  void exchange(int) {}
};

Value take(Value* v) { return std::exchange(*v, {}); }
void other() { Other{}.exchange(1); }
void callback(void (**fn)()) { std::exchange(*fn, nullptr)(); }

void replace(Value* v, Value next) { *v = next; } // expected-error {{[LCPP005]}}
void bad(Value* v) { std::exchange(*v, {}); }     // expected-error {{[LCPP019]}}
void branch(Value* v) {
  if(v->x) (void)std::exchange(*v, {}); // expected-error {{[LCPP019]}}
}
template <class T> void in_template(T* v) { std::exchange(*v, T{}); } // expected-error {{[LCPP019]}}
void loop(Value* v) {
  for(; v->x; std::exchange(*v, {})) {} // expected-error {{[LCPP019]}}
}
void comma(Value* v) { (void)(std::exchange(*v, {}), v->x); }          // expected-error {{[LCPP019]}}
void conditional(Value* v) { v->x ? std::exchange(*v, {}) : Value{}; } // expected-error {{[LCPP019]}}
void unqualified(Value* v) {
  using std::exchange;
  exchange(*v, {}); // expected-error {{[LCPP019]}}
}
