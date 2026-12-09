#include "resident_bootstrap.hpp"
#include "python_human_queue.hpp"
#include <Python.h>
#include <cstdio>

namespace b = pal::native_v1::bootstrap;
namespace c = pal::native_v1::channel;
namespace {
bool output(b::presentation::Json value) {
  auto text = value.dump(-1, ' ', false, b::presentation::Json::error_handler_t::replace);
  return std::fputs(text.c_str(), stdout) >= 0 && std::fputc('\n', stdout) != EOF && std::fflush(stdout) == 0;
}
}
int main(int argc, char** argv) {
  if(argc != 3) return 2;
  PyConfig config;
  PyConfig_InitPythonConfig(&config);
  config.install_signal_handlers = 0;
  config.write_bytecode = 0;
  auto status = PyConfig_SetBytesString(&config, &config.program_name, PAL_NATIVE_PYTHON_EXECUTABLE);
  if(!PyStatus_Exception(status)) status = Py_InitializeFromConfig(&config);
  PyConfig_Clear(&config);
  if(PyStatus_Exception(status)) return 2;
  if(std::string_view(argv[1]) == "--import-only") {
    auto* module = PyImport_ImportModule(argv[2]);
    if(!module) PyErr_Print();
    const bool loaded = module != nullptr;
    Py_XDECREF(module);
    auto final = Py_FinalizeEx();
    return loaded && final == 0 ? 0 : 1;
  }
  auto factory = b::make_registered_language_factory({{"fixture-provider", "1.0.0", argv[2], {"fixture_provider"}}}, b::make_python_language_ports({}));
  if(auto* failure = std::get_if<b::LanguageRegistryCode>(&factory)) {
    output({{"event", "error"}, {"stage", "language_registry"}, {"code", static_cast<int>(*failure)}});
    (void)Py_FinalizeEx();
    return 1;
  }
  auto* thread = PyEval_SaveThread();
  auto code = b::run_common_resident(argv[1], {}, output, c::LocalMountMode::configured, {}, std::get<b::LanguageComposition>(std::move(factory)));
  PyEval_RestoreThread(thread);
  auto final = Py_FinalizeEx();
  return code == b::ResidentBootstrapCode::clean && final == 0 ? 0 : 1;
}
