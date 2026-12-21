// fs_util: checked write loop and atomic file publication
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>

#include "vesta/fs/fs.h"

namespace vesta::fs {
namespace {

std::string join_path(const std::string& dir, const std::string& name) {
  if (dir.empty()) {
    return name;
  }
  if (dir.back() == '/') {
    return dir + name;
  }
  return dir + "/" + name;
}

}  // namespace

Status write_all(File& file, uint64_t off, std::span<const std::byte> data) {
  size_t written = 0;
  while (written < data.size()) {
    if (off > std::numeric_limits<uint64_t>::max() - written) {
      return make_status(Code::kIoError, "EOVERFLOW");
    }
    auto res = file.write_at(off + written, data.subspan(written));
    if (!res) {
      return res.error();
    }
    if (*res == 0 || *res > data.size() - written) {
      return make_status(Code::kIoError, "EIO");
    }
    written += *res;
  }
  return make_status(Code::kOk);
}

Status atomic_publish(Fs& fs, const std::string& dir, const std::string& name,
                      std::span<const std::byte> data) {
  const std::string final_path = join_path(dir, name);
  const std::string tmp_path = final_path + ".tmp";

  auto has_tmp = fs.exists(tmp_path);
  if (!has_tmp) {
    return has_tmp.error();
  }
  if (*has_tmp) {
    Status rm = fs.unlink(tmp_path);
    if (!rm.ok()) {
      return rm;
    }
  }

  auto file = fs.open(tmp_path, OpenMode::kCreateExcl);
  if (!file) {
    return file.error();
  }

  Status ws = write_all(**file, 0, data);
  if (!ws.ok()) {
    return ws;
  }

  Status ss = (*file)->sync_all();
  if (!ss.ok()) {
    return ss;
  }

  file->reset();

  Status rs = fs.rename(tmp_path, final_path);
  if (!rs.ok()) {
    return rs;
  }

  return fs.sync_dir(dir);
}

}  // namespace vesta::fs
