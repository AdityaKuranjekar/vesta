// fs_util: stub until T050
#include "vesta/fs/fs.h"

namespace vesta::fs {

Status write_all(File&, uint64_t, std::span<const std::byte>) { unimplemented("write_all"); }

Status atomic_publish(Fs&, const std::string&, const std::string&, std::span<const std::byte>) {
  unimplemented("atomic_publish");
}

}  // namespace vesta::fs
