// engine: stub until T101
#include "vesta/storage/engine.h"

namespace vesta::storage {

Status validate_options(const Options&) { unimplemented("validate_options"); }
Result<session::Version> Engine::get(const std::string&, const std::string&,
                                     std::optional<uint64_t>, std::optional<std::string>) {
  unimplemented("Engine::get");
}
Result<std::string> Engine::get_blob(const std::string&, const std::string&, uint64_t,
                                     const std::string&, uint32_t, uint64_t, uint64_t) {
  unimplemented("Engine::get_blob");
}
Result<std::string> Engine::read_blob_for_cache(const std::string&,
                                                const std::array<std::byte, 32>&, uint64_t) {
  unimplemented("Engine::read_blob_for_cache");
}
Status Engine::snapshot_now() { unimplemented("Engine::snapshot_now"); }
Stats Engine::stats(const std::string&) const { unimplemented("Engine::stats"); }
std::shared_ptr<const Root> Engine::root() const { unimplemented("Engine::root"); }

}  // namespace vesta::storage
