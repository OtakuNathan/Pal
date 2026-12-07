#pragma once
#include <string>

namespace pal::native_v1::bootstrap {
// Local diagnostic command. It does not expose checkpoint payloads or keys.
int check_checkpoint(std::string root);
}
