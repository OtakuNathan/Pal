#pragma once
#include "../artifact/write_repository.hpp"
namespace portal::pal_live {
class ArtifactWriteRepository {
    artifact_read::WriteOwner owner_;

  public:
    ArtifactWriteRepository(unsigned version, std::string path);
    artifact_read::WriteReceipt status() const;
    artifact_read::WriteReceipt mutate(unsigned op, artifact_read::Mutation value,
                                       std::string timestamp) const;
};
}
