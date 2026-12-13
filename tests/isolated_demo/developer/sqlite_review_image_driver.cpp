#include "review_image.hpp"
#include <dlfcn.h>
#include <iostream>
using namespace pal::native_v1;
int main(int argc, char** argv) {
  if(argc != 8) return 1;
  auto* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if(!lib) return 2;
  auto entry = reinterpret_cast<bootstrap::ReviewImageEntry>(dlsym(lib, "pal_review_image_v1"));
  if(!entry) return 3;
  auto* api = entry();
  if(!api || api->size != sizeof(bootstrap::ReviewImageV1)) return 4;
  bootstrap::ReviewProviderSelection selection{argv[2], "sqlite_vec_l3", argv[3], {}};
  memory::recall::Query query{};
  query.provider = selection.provider;
  query.mem_ref = argv[4];
  query.task_id = argv[5];
  query.scope = argv[6];
  if(*argv[7]) query.kind = argv[7];
  auto proof = api->binding(selection);
  auto result = api->exact(std::move(selection), std::move(query));
  if(dlclose(lib)) return 5;
  if(proof.ready != result.accepted) return 6;
  if(!result.accepted) return 7;
  std::cout << result.hits << '\n' << result.metadata << '\n';
}
