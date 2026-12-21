// crash_fs: stub until T051
#include "vesta/fs/crash_fs.h"

namespace vesta::fs {

struct CrashFs::Impl {};

CrashFs::CrashFs(uint64_t) : impl_(std::make_unique<Impl>()) { unimplemented("CrashFs"); }
CrashFs::~CrashFs() = default;
void CrashFs::crash(CrashMode) { unimplemented("CrashFs::crash"); }
void CrashFs::arm_crash_at(uint64_t) { unimplemented("CrashFs::arm_crash_at"); }
void CrashFs::disarm_crash() { unimplemented("CrashFs::disarm_crash"); }
void CrashFs::inject(FaultKind, uint64_t) { unimplemented("CrashFs::inject"); }
void CrashFs::set_sync_gate(std::function<void()>) { unimplemented("CrashFs::set_sync_gate"); }
uint64_t CrashFs::op_count() const { unimplemented("CrashFs::op_count"); }
std::vector<std::string> CrashFs::trace() const { unimplemented("CrashFs::trace"); }
void CrashFs::clear_trace() { unimplemented("CrashFs::clear_trace"); }
Result<std::vector<std::byte>> CrashFs::durable_bytes(const std::string&) const {
  unimplemented("CrashFs::durable_bytes");
}
Result<std::unique_ptr<File>> CrashFs::open(const std::string&, OpenMode) {
  unimplemented("CrashFs::open");
}
Status CrashFs::rename(const std::string&, const std::string&) { unimplemented("CrashFs::rename"); }
Status CrashFs::unlink(const std::string&) { unimplemented("CrashFs::unlink"); }
Status CrashFs::sync_dir(const std::string&) { unimplemented("CrashFs::sync_dir"); }
Status CrashFs::mkdir(const std::string&) { unimplemented("CrashFs::mkdir"); }
Result<std::vector<std::string>> CrashFs::list(const std::string&) {
  unimplemented("CrashFs::list");
}
Result<bool> CrashFs::exists(const std::string&) { unimplemented("CrashFs::exists"); }
Status CrashFs::lock_exclusive(const std::string&) { unimplemented("CrashFs::lock_exclusive"); }

}  // namespace vesta::fs
