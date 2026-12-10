#pragma once
#include "../artifact/write_repository.hpp"
namespace portal::pal_live {
class ArtifactWriteRepository {
  artifact_read::WriteOwner owner_;

public:
  ArtifactWriteRepository(unsigned version, std::string path) : owner_(version, std::move(path)) {}
  artifact_read::WriteReceipt status() const { return owner_.status(); }
  artifact_read::WriteReceipt mutate(unsigned op, artifact_read::Mutation value, std::string timestamp) const {
    return owner_.mutate(op, std::move(value), std::move(timestamp));
  }
};
}
