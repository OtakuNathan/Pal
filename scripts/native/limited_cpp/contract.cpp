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

void replace(Value* v, Value next) { *v = next; }
int standalone(int a, int b) {
  if(a = b; a != 0) return a;
  return 0;
}
void chain(int a, int b) { a = b = 0; } // expected-error {{[LCPP005]}}
struct Borrowed {
  int* address;
};
void replace(Borrowed* v, Borrowed next) { *v = next; } // expected-error {{[LCPP005]}}
void bad(Value* v) { std::exchange(*v, {}); }           // expected-error {{[LCPP019]}}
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

// Probe the business restrictions with the production exception policy.
#include <exception>
#include <typeinfo>
void jump() {
  goto exit; // expected-error {{[LCPP020]}}
exit:;
}
struct Pointers {
  void* (*slots)[4]; // expected-error {{[LCPP021]}}
};
int global_count; // expected-error {{[LCPP022]}}
struct Abstract {
  virtual void invoke() = 0; // expected-error {{[LCPP023]}}
};
auto type_name() { return typeid(int).name(); } // expected-error {{[LCPP024]}}
void propagate(std::exception_ptr e) { std::rethrow_exception(e); } // expected-error {{[LCPP025]}}
void* operator new(std::size_t, int); // expected-error {{[LCPP026]}}
struct Hidden {
  mutable int n; // expected-error {{[LCPP027]}}
};
void implicit_arg(int n = 0); // expected-error {{[LCPP028]}}
void unchecked(int, ...); // expected-error {{[LCPP029]}}
union Untagged { int i; float f; }; // expected-error {{[LCPP030]}}
int* remove_const(int const* p) { return const_cast<int*>(p); } // expected-error {{[LCPP031]}}

// Dependent overload sets have no bound type until substitution.
struct Concrete {
  void invoke(int);
  void invoke(double);
};
template<class T> void apply(Concrete impl, T value) { impl.invoke(value); }
void valid_call() { apply(Concrete{}, 1); }
