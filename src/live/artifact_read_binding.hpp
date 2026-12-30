#pragma once
#include "../artifact/read_repository.hpp"
namespace portal::pal_live {
namespace artifact_read = ::pal::native_v1::artifact::read_repository;
class ArtifactReadRepository {
    artifact_read::Owner owner_;

  public:
    ArtifactReadRepository(unsigned version, std::string path);
    artifact_read::Receipt status() const;
    artifact_read::Receipt query(unsigned operation, std::string a, std::string b) const;
};
}
