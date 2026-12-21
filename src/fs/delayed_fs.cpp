// delayed_fs: stub until T200
#include "vesta/fs/delayed_fs.h"

namespace vesta::fs {

struct DelayedFs::Impl {};

DelayedFs::DelayedFs(Fs&, DelayModel, Sleeper) : impl_(std::make_unique<Impl>()) {
  unimplemented("DelayedFs");
}
DelayedFs::~DelayedFs() = default;
Result<std::unique_ptr<File>> DelayedFs::open(const std::string&, OpenMode) {
  unimplemented("DelayedFs::open");
}
Status DelayedFs::rename(const std::string&, const std::string&) {
  unimplemented("DelayedFs::rename");
}
Status DelayedFs::unlink(const std::string&) { unimplemented("DelayedFs::unlink"); }
Status DelayedFs::sync_dir(const std::string&) { unimplemented("DelayedFs::sync_dir"); }
Status DelayedFs::mkdir(const std::string&) { unimplemented("DelayedFs::mkdir"); }
Result<std::vector<std::string>> DelayedFs::list(const std::string&) {
  unimplemented("DelayedFs::list");
}
Result<bool> DelayedFs::exists(const std::string&) { unimplemented("DelayedFs::exists"); }
Status DelayedFs::lock_exclusive(const std::string&) { unimplemented("DelayedFs::lock_exclusive"); }

}  // namespace vesta::fs
