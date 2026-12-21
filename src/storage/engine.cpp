// engine: stub until T101
#include "vesta/storage/engine.h"

namespace vesta::storage {

struct Engine::Impl {};

Status validate_options(const Options&) { unimplemented("validate_options"); }
Engine::Engine(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Engine::~Engine() = default;
Result<std::unique_ptr<Engine>> Engine::open(fs::Fs&, Options) { unimplemented("Engine::open"); }
void Engine::submit(session::Mutation, Completion) { unimplemented("Engine::submit"); }
bool Engine::step_batch() { unimplemented("Engine::step_batch"); }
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
bool Engine::write_path_open() const { unimplemented("Engine::write_path_open"); }
Stats Engine::stats(const std::string&) const { unimplemented("Engine::stats"); }
std::shared_ptr<const Root> Engine::root() const { unimplemented("Engine::root"); }
void Engine::shutdown() { unimplemented("Engine::shutdown"); }

}  // namespace vesta::storage
