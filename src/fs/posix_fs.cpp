// posix_fs: stub until T050
#include <memory>

#include "vesta/fs/fs.h"

namespace vesta::fs {

std::unique_ptr<Fs> make_posix_fs() { unimplemented("make_posix_fs"); }

Result<std::array<std::byte, 16>> random_uuid() { unimplemented("random_uuid"); }

}  // namespace vesta::fs
