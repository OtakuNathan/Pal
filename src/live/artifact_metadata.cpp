#include "artifact_read_binding.hpp"
#include "artifact_write_binding.hpp"

namespace portal::pal_live {
ArtifactReadRepository::ArtifactReadRepository(unsigned version, std::string path)
    : owner_(version, std::move(path)) {}
artifact_read::Receipt ArtifactReadRepository::status() const {
    return owner_.status();
}
artifact_read::Receipt ArtifactReadRepository::query(unsigned operation, std::string a,
                                                     std::string b) const {
    return owner_.query(operation, std::move(a), std::move(b));
}
ArtifactWriteRepository::ArtifactWriteRepository(unsigned version, std::string path)
    : owner_(version, std::move(path)) {}
artifact_read::WriteReceipt ArtifactWriteRepository::status() const {
    return owner_.status();
}
artifact_read::WriteReceipt ArtifactWriteRepository::mutate(unsigned op,
                                                            artifact_read::Mutation value,
                                                            std::string timestamp) const {
    return owner_.mutate(op, std::move(value), std::move(timestamp));
}
}
