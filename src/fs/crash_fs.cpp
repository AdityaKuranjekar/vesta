// crash_fs: in-memory Fs modeling volatile vs durable state and fault injection
#include "vesta/fs/crash_fs.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vesta::fs {
namespace {

constexpr uint64_t kRelRootId = 1;
constexpr uint64_t kAbsRootId = 2;
constexpr uint64_t kFirstInodeId = 3;
constexpr uint64_t kPageSize = 4096;
constexpr uint64_t kSectorSize = 512;

enum class FileOpKind : uint8_t { kWrite, kTruncate };
enum class DirOpKind : uint8_t { kPut, kRemove };

struct PendingFileOp {
  FileOpKind kind = FileOpKind::kWrite;
  uint64_t off_or_size = 0;
  std::vector<std::byte> data;
};

struct FileInode {
  uint64_t id = 0;
  std::vector<std::byte> durable;
  std::vector<std::byte> live;
  std::vector<PendingFileOp> pending;
};

struct DirEntry {
  bool is_dir = false;
  uint64_t inode_id = 0;
};

struct DirOp {
  DirOpKind kind = DirOpKind::kPut;
  std::string name;
  DirEntry entry;
};

struct DirInode {
  uint64_t id = 0;
  std::map<std::string, DirEntry> durable;
  std::map<std::string, DirEntry> live;
  std::vector<DirOp> pending;
};

std::string normalize_path(std::string_view raw) {
  const bool abs = !raw.empty() && raw.front() == '/';
  std::vector<std::string_view> parts;
  for (size_t pos = 0; pos < raw.size();) {
    const size_t slash = raw.find('/', pos);
    const size_t end = (slash == std::string_view::npos) ? raw.size() : slash;
    const std::string_view part = raw.substr(pos, end - pos);
    if (!part.empty() && part != ".") {
      if (part == ".." && !parts.empty() && parts.back() != "..") {
        parts.pop_back();
      } else if (part != ".." || !abs) {
        parts.push_back(part);
      }
    }
    pos = (slash == std::string_view::npos) ? raw.size() : slash + 1;
  }
  if (parts.empty()) {
    return abs ? "/" : ".";
  }
  std::string out = abs ? "/" : "";
  for (size_t idx = 0; idx < parts.size(); ++idx) {
    if (idx > 0) {
      out.push_back('/');
    }
    out.append(parts[idx]);
  }
  return out;
}

std::pair<std::string, std::string> split_parent(const std::string& norm) {
  if (norm == "." || norm == "/") {
    return {norm, ""};
  }
  const size_t slash = norm.rfind('/');
  if (slash == std::string::npos) {
    return {".", norm};
  }
  if (slash == 0) {
    return {"/", norm.substr(1)};
  }
  return {norm.substr(0, slash), norm.substr(slash + 1)};
}

std::string_view mode_name(OpenMode mode) {
  switch (mode) {
    case OpenMode::kRead:
      return "read";
    case OpenMode::kCreateExcl:
      return "create_excl";
    case OpenMode::kReadWrite:
      return "read_write";
  }
  return "read";
}

void apply_write_buf(std::vector<std::byte>& buf, uint64_t off, std::span<const std::byte> data) {
  if (data.empty()) {
    return;
  }
  const auto end = static_cast<size_t>(off) + data.size();
  if (end > buf.size()) {
    buf.resize(end, std::byte{0});
  }
  std::ranges::copy(data, buf.begin() + static_cast<std::ptrdiff_t>(off));
}

void copy_live_slice(std::vector<std::byte>& dst, const std::vector<std::byte>& src, size_t start,
                     size_t end) {
  if (end <= start) {
    return;
  }
  if (end > dst.size()) {
    dst.resize(end, std::byte{0});
  }
  std::copy(src.begin() + static_cast<std::ptrdiff_t>(start),
            src.begin() + static_cast<std::ptrdiff_t>(end),
            dst.begin() + static_cast<std::ptrdiff_t>(start));
}

void crash_inode_prefix(FileInode& inode, std::mt19937_64& rng) {
  uint64_t total = 0;
  for (const auto& entry : inode.pending) {
    total += (entry.kind == FileOpKind::kWrite)
                 ? std::max<uint64_t>(1, static_cast<uint64_t>(entry.data.size()))
                 : 1;
  }
  uint64_t keep = (total == 0 || (rng() & 1ULL) == 0) ? 0 : (1 + (rng() % total));
  for (const auto& entry : inode.pending) {
    if (keep == 0) {
      break;
    }
    if (entry.kind == FileOpKind::kTruncate) {
      inode.durable.resize(static_cast<size_t>(entry.off_or_size), std::byte{0});
      --keep;
      continue;
    }
    const auto len = static_cast<uint64_t>(entry.data.size());
    const uint64_t take = (len == 0) ? 1 : std::min(keep, len);
    if (len > 0) {
      apply_write_buf(inode.durable, entry.off_or_size,
                      std::span<const std::byte>(entry.data.data(), static_cast<size_t>(take)));
    }
    keep -= take;
  }
  inode.live = inode.durable;
  inode.pending.clear();
}

void crash_inode_zero_tail(FileInode& inode, std::mt19937_64& rng) {
  const size_t dur_sz = inode.durable.size();
  const size_t tgt_sz = inode.live.size();
  std::vector<std::byte> res = inode.durable;
  if (tgt_sz > dur_sz) {
    const size_t growth = tgt_sz - dur_sz;
    const size_t keep = ((rng() & 1ULL) == 0) ? 0 : static_cast<size_t>(rng() % growth);
    res.resize(tgt_sz, std::byte{0});
    copy_live_slice(res, inode.live, dur_sz, dur_sz + keep);
  } else {
    for (const auto& entry : std::ranges::reverse_view(inode.pending)) {
      if (entry.kind == FileOpKind::kWrite && !entry.data.empty()) {
        const auto off = static_cast<size_t>(entry.off_or_size);
        const size_t end = std::min(res.size(), off + entry.data.size());
        if (end > off) {
          const size_t keep = ((rng() & 1ULL) == 0) ? 0 : static_cast<size_t>(rng() % (end - off));
          std::fill(res.begin() + static_cast<std::ptrdiff_t>(off + keep),
                    res.begin() + static_cast<std::ptrdiff_t>(end), std::byte{0});
        }
        break;
      }
    }
  }
  inode.durable = std::move(res);
  inode.live = inode.durable;
  inode.pending.clear();
}

bool page_differs(const std::vector<std::byte>& lhs, const std::vector<std::byte>& rhs,
                  uint64_t page) {
  const auto start = static_cast<size_t>(page * kPageSize);
  const auto end = start + static_cast<size_t>(kPageSize);
  const size_t lhs_end = std::min(end, lhs.size());
  const size_t rhs_end = std::min(end, rhs.size());
  if (lhs_end != rhs_end) {
    return true;
  }
  return lhs_end > start && !std::equal(lhs.begin() + static_cast<std::ptrdiff_t>(start),
                                        lhs.begin() + static_cast<std::ptrdiff_t>(lhs_end),
                                        rhs.begin() + static_cast<std::ptrdiff_t>(start));
}

void crash_inode_random_pages(FileInode& inode, std::mt19937_64& rng) {
  const uint64_t max_sz = std::max(inode.durable.size(), inode.live.size());
  const uint64_t num_pages = (max_sz + kPageSize - 1) / kPageSize;
  std::vector<uint64_t> dirty;
  for (uint64_t page = 0; page < num_pages; ++page) {
    if (page_differs(inode.durable, inode.live, page)) {
      dirty.push_back(page);
    }
  }
  std::vector<std::byte> res = inode.durable;
  if (dirty.size() == 1) {
    const auto p_start = static_cast<size_t>(dirty.front() * kPageSize);
    const size_t p_end = std::min(p_start + static_cast<size_t>(kPageSize), inode.live.size());
    if ((rng() & 1ULL) != 0 && p_end > p_start + 1) {
      const size_t span = p_end - p_start;
      const size_t step = (span >= kSectorSize * 2) ? static_cast<size_t>(kSectorSize) : (span / 2);
      copy_live_slice(res, inode.live, p_start + step, p_end);
    }
  } else if (dirty.size() >= 2) {
    std::vector<uint64_t> chosen;
    for (uint64_t page : dirty) {
      if ((rng() & 1ULL) != 0) {
        chosen.push_back(page);
      }
    }
    if (chosen.size() == dirty.size()) {
      chosen.erase(chosen.begin() + static_cast<std::ptrdiff_t>(rng() % chosen.size()));
    }
    for (uint64_t page : chosen) {
      const auto start = static_cast<size_t>(page * kPageSize);
      copy_live_slice(res, inode.live, start,
                      std::min(start + static_cast<size_t>(kPageSize), inode.live.size()));
    }
  }
  inode.durable = std::move(res);
  inode.live = inode.durable;
  inode.pending.clear();
}

}  // namespace

struct CrashFs::Impl {
  class CrashFile final : public File {
   public:
    CrashFile(Impl* impl, uint64_t inode_id, std::string path, bool writable)
        : impl_(impl), inode_id_(inode_id), path_(std::move(path)), writable_(writable) {}
    Result<size_t> write_at(uint64_t off, std::span<const std::byte> data) override {
      return impl_->do_write(inode_id_, path_, writable_, off, data);
    }
    Result<size_t> read_at(uint64_t off, std::span<std::byte> out) override {
      return impl_->do_read(inode_id_, out, off);
    }
    Status sync_data() override { return impl_->do_sync(inode_id_, path_, false); }
    Status sync_all() override { return impl_->do_sync(inode_id_, path_, true); }
    Result<uint64_t> size() override { return impl_->do_size(inode_id_); }
    Status truncate(uint64_t new_size) override {
      return impl_->do_truncate(inode_id_, path_, writable_, new_size);
    }

   private:
    Impl* impl_;
    uint64_t inode_id_;
    std::string path_;
    bool writable_;
  };

  explicit Impl(uint64_t seed) : rng_(seed) {
    dirs_.emplace(kRelRootId, DirInode{.id = kRelRootId, .durable = {}, .live = {}, .pending = {}});
    dirs_.emplace(kAbsRootId, DirInode{.id = kAbsRootId, .durable = {}, .live = {}, .pending = {}});
  }

  uint64_t begin_op_locked() {
    if (armed_crash_at_.has_value() && op_count_ == *armed_crash_at_) {
      armed_crash_at_.reset();
      throw CrashPoint{};
    }
    return op_count_++;
  }

  bool has_fault_locked(uint64_t idx, FaultKind kind) const {
    const auto iter = faults_.find(idx);
    return iter != faults_.end() &&
           std::find(iter->second.begin(), iter->second.end(), kind) != iter->second.end();
  }

  std::optional<DirEntry> resolve_locked(const std::string& norm, bool use_durable) const {
    if (norm == ".") {
      return DirEntry{.is_dir = true, .inode_id = kRelRootId};
    }
    if (norm == "/") {
      return DirEntry{.is_dir = true, .inode_id = kAbsRootId};
    }
    uint64_t cur = (norm.front() == '/') ? kAbsRootId : kRelRootId;
    for (size_t pos = (norm.front() == '/') ? 1 : 0; pos < norm.size();) {
      const size_t slash = norm.find('/', pos);
      const size_t end = (slash == std::string::npos) ? norm.size() : slash;
      const auto dir_it = dirs_.find(cur);
      if (dir_it == dirs_.end()) {
        return std::nullopt;
      }
      const auto& map = use_durable ? dir_it->second.durable : dir_it->second.live;
      const auto ent_it = map.find(norm.substr(pos, end - pos));
      if (ent_it == map.end()) {
        return std::nullopt;
      }
      if (slash == std::string::npos) {
        return ent_it->second;
      }
      if (!ent_it->second.is_dir) {
        return std::nullopt;
      }
      cur = ent_it->second.inode_id;
      pos = slash + 1;
    }
    return std::nullopt;
  }

  DirInode* resolve_dir_locked(const std::string& norm) {
    const auto ent = resolve_locked(norm, false);
    if (!ent.has_value() || !ent->is_dir) {
      return nullptr;
    }
    const auto iter = dirs_.find(ent->inode_id);
    return (iter == dirs_.end()) ? nullptr : &iter->second;
  }

  uint64_t create_file_locked(DirInode& parent, const std::string& name) {
    const uint64_t inode_id = next_inode_id_++;
    files_.emplace(inode_id, FileInode{.id = inode_id, .durable = {}, .live = {}, .pending = {}});
    const DirEntry entry{.is_dir = false, .inode_id = inode_id};
    parent.live[name] = entry;
    parent.pending.push_back(DirOp{.kind = DirOpKind::kPut, .name = name, .entry = entry});
    return inode_id;
  }

  Result<size_t> do_write(uint64_t inode_id, const std::string& path, bool writable, uint64_t off,
                          std::span<const std::byte> data) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!writable) {
      return make_error(Code::kIoError, "EBADF");
    }
    const uint64_t idx = begin_op_locked();
    if (has_fault_locked(idx, FaultKind::kWriteEio) || has_fault_locked(idx, FaultKind::kEnospc)) {
      const char* err = has_fault_locked(idx, FaultKind::kWriteEio) ? "EIO" : "ENOSPC";
      trace_.push_back("write " + path + " " + std::to_string(off) + " 0");
      return make_error(Code::kIoError, err);
    }
    size_t len = data.size();
    if (has_fault_locked(idx, FaultKind::kShortWrite) && len > 1) {
      len = std::max<size_t>(1, len / 2);
    }
    trace_.push_back("write " + path + " " + std::to_string(off) + " " + std::to_string(len));
    const auto iter = files_.find(inode_id);
    if (iter == files_.end()) {
      return make_error(Code::kIoError, "ESTALE");
    }
    if (len > 0) {
      const auto slice = data.first(len);
      apply_write_buf(iter->second.live, off, slice);
      iter->second.pending.push_back(PendingFileOp{
          .kind = FileOpKind::kWrite, .off_or_size = off, .data = {slice.begin(), slice.end()}});
    }
    return len;
  }

  Result<size_t> do_read(uint64_t inode_id, std::span<std::byte> out, uint64_t off) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto iter = files_.find(inode_id);
    if (iter == files_.end()) {
      return make_error(Code::kIoError, "ESTALE");
    }
    const auto& buf = iter->second.live;
    if (off >= buf.size()) {
      return size_t{0};
    }
    const size_t count = std::min(buf.size() - static_cast<size_t>(off), out.size());
    std::copy_n(buf.begin() + static_cast<std::ptrdiff_t>(off), count, out.begin());
    return count;
  }

  Status do_sync(uint64_t inode_id, const std::string& path, bool all) {
    std::function<void()> gate;
    uint64_t idx = 0;
    {
      std::lock_guard<std::mutex> lock(mu_);
      idx = begin_op_locked();
      trace_.push_back(std::string(all ? "sync_all " : "sync_data ") + path);
      if (has_fault_locked(idx, FaultKind::kStallSync) || (!stall_sync_targeted_ && sync_gate_)) {
        gate = sync_gate_;
      }
    }
    if (gate) {
      gate();
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (has_fault_locked(idx, FaultKind::kSyncEio)) {
      return make_status(Code::kIoError, "EIO");
    }
    const auto iter = files_.find(inode_id);
    if (iter == files_.end()) {
      return make_status(Code::kIoError, "ESTALE");
    }
    iter->second.durable = iter->second.live;
    iter->second.pending.clear();
    return Status{};
  }

  Result<uint64_t> do_size(uint64_t inode_id) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto iter = files_.find(inode_id);
    if (iter == files_.end()) {
      return make_error(Code::kIoError, "ESTALE");
    }
    return static_cast<uint64_t>(iter->second.live.size());
  }

  Status do_truncate(uint64_t inode_id, const std::string& path, bool writable, uint64_t new_size) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!writable) {
      return make_status(Code::kIoError, "EBADF");
    }
    const uint64_t idx = begin_op_locked();
    trace_.push_back("truncate " + path + " " + std::to_string(new_size));
    if (has_fault_locked(idx, FaultKind::kEnospc)) {
      return make_status(Code::kIoError, "ENOSPC");
    }
    const auto iter = files_.find(inode_id);
    if (iter == files_.end()) {
      return make_status(Code::kIoError, "ESTALE");
    }
    iter->second.live.resize(static_cast<size_t>(new_size), std::byte{0});
    iter->second.pending.push_back(
        PendingFileOp{.kind = FileOpKind::kTruncate, .off_or_size = new_size, .data = {}});
    return Status{};
  }

  mutable std::mutex mu_;
  std::mt19937_64 rng_;
  uint64_t next_inode_id_ = kFirstInodeId;
  uint64_t op_count_ = 0;
  std::optional<uint64_t> armed_crash_at_;
  std::map<uint64_t, std::vector<FaultKind>> faults_;
  bool stall_sync_targeted_ = false;
  std::function<void()> sync_gate_;
  std::vector<std::string> trace_;
  std::map<uint64_t, FileInode> files_;
  std::map<uint64_t, DirInode> dirs_;
  std::set<std::string> locks_;
};

CrashFs::CrashFs(uint64_t seed) : impl_(std::make_unique<Impl>(seed)) {}
CrashFs::~CrashFs() = default;

void CrashFs::crash(CrashMode mode) {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  impl_->armed_crash_at_.reset();
  impl_->locks_.clear();
  for (auto& [dir_id, dir] : impl_->dirs_) {
    dir.live = dir.durable;
    dir.pending.clear();
  }
  for (auto& [file_id, inode] : impl_->files_) {
    if (inode.pending.empty()) {
      inode.live = inode.durable;
    } else if (mode == CrashMode::kPrefix) {
      crash_inode_prefix(inode, impl_->rng_);
    } else if (mode == CrashMode::kZeroTail) {
      crash_inode_zero_tail(inode, impl_->rng_);
    } else {
      crash_inode_random_pages(inode, impl_->rng_);
    }
  }
}

void CrashFs::arm_crash_at(uint64_t op_index) {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  impl_->armed_crash_at_ = op_index;
}

void CrashFs::disarm_crash() {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  impl_->armed_crash_at_.reset();
}

void CrashFs::inject(FaultKind kind, uint64_t op_index) {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  impl_->faults_[op_index].push_back(kind);
  if (kind == FaultKind::kStallSync) {
    impl_->stall_sync_targeted_ = true;
  }
}

void CrashFs::set_sync_gate(std::function<void()> gate) {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  impl_->sync_gate_ = std::move(gate);
  if (!impl_->sync_gate_) {
    impl_->stall_sync_targeted_ = false;
  }
}

uint64_t CrashFs::op_count() const {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  return impl_->op_count_;
}

std::vector<std::string> CrashFs::trace() const {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  return impl_->trace_;
}

void CrashFs::clear_trace() {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  impl_->trace_.clear();
}

Result<std::vector<std::byte>> CrashFs::durable_bytes(const std::string& path) const {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  const std::string norm = normalize_path(path);
  auto ent = impl_->resolve_locked(norm, true);
  if (!ent.has_value()) {
    ent = impl_->resolve_locked(norm, false);
  }
  if (!ent.has_value()) {
    return make_error(Code::kNotFound, "ENOENT");
  }
  if (ent->is_dir) {
    return make_error(Code::kIoError, "EISDIR");
  }
  return impl_->files_.at(ent->inode_id).durable;
}

Result<std::unique_ptr<File>> CrashFs::open(const std::string& path, OpenMode mode) {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  const std::string norm = normalize_path(path);
  const uint64_t idx = impl_->begin_op_locked();
  impl_->trace_.push_back("open " + norm + " " + std::string(mode_name(mode)));
  if (mode == OpenMode::kCreateExcl && impl_->has_fault_locked(idx, FaultKind::kEnospc)) {
    return make_error(Code::kIoError, "ENOSPC");
  }
  const auto [parent_path, name] = split_parent(norm);
  if (name.empty()) {
    return make_error(Code::kIoError, "EISDIR");
  }
  DirInode* parent = impl_->resolve_dir_locked(parent_path);
  if (parent == nullptr) {
    return make_error(Code::kNotFound, "ENOENT");
  }
  const auto iter = parent->live.find(name);
  if (mode == OpenMode::kCreateExcl) {
    if (iter != parent->live.end()) {
      return make_error(Code::kAlreadyExists, "EEXIST");
    }
    const uint64_t inode_id = impl_->create_file_locked(*parent, name);
    return std::make_unique<Impl::CrashFile>(impl_.get(), inode_id, norm, true);
  }
  if (iter == parent->live.end()) {
    return make_error(Code::kNotFound, "ENOENT");
  }
  if (iter->second.is_dir) {
    return make_error(Code::kIoError, "EISDIR");
  }
  return std::make_unique<Impl::CrashFile>(impl_.get(), iter->second.inode_id, norm,
                                           mode != OpenMode::kRead);
}

Status CrashFs::rename(const std::string& from, const std::string& to) {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  const std::string n_from = normalize_path(from);
  const std::string n_to = normalize_path(to);
  (void)impl_->begin_op_locked();
  impl_->trace_.push_back("rename " + n_from + " " + n_to);
  const auto [from_dir_path, from_name] = split_parent(n_from);
  const auto [to_dir_path, to_name] = split_parent(n_to);
  if (from_name.empty() || to_name.empty()) {
    return make_status(Code::kInvalidArgument, "EINVAL");
  }
  DirInode* from_dir = impl_->resolve_dir_locked(from_dir_path);
  DirInode* to_dir = impl_->resolve_dir_locked(to_dir_path);
  if (from_dir == nullptr || to_dir == nullptr) {
    return make_status(Code::kNotFound, "ENOENT");
  }
  const auto src_it = from_dir->live.find(from_name);
  if (src_it == from_dir->live.end()) {
    return make_status(Code::kNotFound, "ENOENT");
  }
  if (n_from == n_to) {
    return Status{};
  }
  const DirEntry src = src_it->second;
  if (const auto dst_it = to_dir->live.find(to_name); dst_it != to_dir->live.end()) {
    if (dst_it->second.is_dir != src.is_dir) {
      return make_status(Code::kIoError, dst_it->second.is_dir ? "EISDIR" : "ENOTDIR");
    }
    if (dst_it->second.is_dir && !impl_->dirs_.at(dst_it->second.inode_id).live.empty()) {
      return make_status(Code::kIoError, "ENOTEMPTY");
    }
  }
  from_dir->live.erase(from_name);
  from_dir->pending.push_back(DirOp{.kind = DirOpKind::kRemove, .name = from_name, .entry = {}});
  to_dir->live[to_name] = src;
  to_dir->pending.push_back(DirOp{.kind = DirOpKind::kPut, .name = to_name, .entry = src});
  return Status{};
}

Status CrashFs::unlink(const std::string& path) {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  const std::string norm = normalize_path(path);
  (void)impl_->begin_op_locked();
  impl_->trace_.push_back("unlink " + norm);
  const auto [parent_path, name] = split_parent(norm);
  if (name.empty()) {
    return make_status(Code::kIoError, "EISDIR");
  }
  DirInode* parent = impl_->resolve_dir_locked(parent_path);
  if (parent == nullptr) {
    return make_status(Code::kNotFound, "ENOENT");
  }
  const auto iter = parent->live.find(name);
  if (iter == parent->live.end()) {
    return make_status(Code::kNotFound, "ENOENT");
  }
  if (iter->second.is_dir) {
    return make_status(Code::kIoError, "EISDIR");
  }
  parent->live.erase(iter);
  parent->pending.push_back(DirOp{.kind = DirOpKind::kRemove, .name = name, .entry = {}});
  return Status{};
}

Status CrashFs::sync_dir(const std::string& dir) {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  const std::string norm = normalize_path(dir);
  const uint64_t idx = impl_->begin_op_locked();
  impl_->trace_.push_back("sync_dir " + norm);
  if (impl_->has_fault_locked(idx, FaultKind::kDirSyncEio)) {
    return make_status(Code::kIoError, "EIO");
  }
  const auto ent = impl_->resolve_locked(norm, false);
  if (!ent.has_value()) {
    return make_status(Code::kNotFound, "ENOENT");
  }
  if (!ent->is_dir) {
    return make_status(Code::kIoError, "ENOTDIR");
  }
  DirInode& node = impl_->dirs_.at(ent->inode_id);
  for (const auto& dir_op : node.pending) {
    if (dir_op.kind == DirOpKind::kPut) {
      node.durable[dir_op.name] = dir_op.entry;
    } else {
      node.durable.erase(dir_op.name);
    }
  }
  node.pending.clear();
  return Status{};
}

Status CrashFs::mkdir(const std::string& path) {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  const std::string norm = normalize_path(path);
  const uint64_t idx = impl_->begin_op_locked();
  impl_->trace_.push_back("mkdir " + norm);
  if (impl_->has_fault_locked(idx, FaultKind::kEnospc)) {
    return make_status(Code::kIoError, "ENOSPC");
  }
  const auto [parent_path, name] = split_parent(norm);
  if (name.empty()) {
    return make_status(Code::kAlreadyExists, "EEXIST");
  }
  DirInode* parent = impl_->resolve_dir_locked(parent_path);
  if (parent == nullptr) {
    return make_status(Code::kNotFound, "ENOENT");
  }
  if (parent->live.contains(name)) {
    return make_status(Code::kAlreadyExists, "EEXIST");
  }
  const uint64_t inode_id = impl_->next_inode_id_++;
  impl_->dirs_.emplace(inode_id,
                       DirInode{.id = inode_id, .durable = {}, .live = {}, .pending = {}});
  const DirEntry entry{.is_dir = true, .inode_id = inode_id};
  parent->live[name] = entry;
  parent->pending.push_back(DirOp{.kind = DirOpKind::kPut, .name = name, .entry = entry});
  return Status{};
}

Result<std::vector<std::string>> CrashFs::list(const std::string& dir) {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  const auto ent = impl_->resolve_locked(normalize_path(dir), false);
  if (!ent.has_value()) {
    return make_error(Code::kNotFound, "ENOENT");
  }
  if (!ent->is_dir) {
    return make_error(Code::kIoError, "ENOTDIR");
  }
  std::vector<std::string> names;
  for (const auto& [name, entry] : impl_->dirs_.at(ent->inode_id).live) {
    names.push_back(name);
  }
  return names;
}

Result<bool> CrashFs::exists(const std::string& path) {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  return impl_->resolve_locked(normalize_path(path), false).has_value();
}

Status CrashFs::lock_exclusive(const std::string& lockfile) {
  std::lock_guard<std::mutex> lock(impl_->mu_);
  const std::string norm = normalize_path(lockfile);
  const auto [parent_path, name] = split_parent(norm);
  if (name.empty()) {
    return make_status(Code::kIoError, "EISDIR");
  }
  DirInode* parent = impl_->resolve_dir_locked(parent_path);
  if (parent == nullptr) {
    return make_status(Code::kNotFound, "ENOENT");
  }
  if (impl_->locks_.contains(norm)) {
    return make_status(Code::kIoError, "EWOULDBLOCK");
  }
  if (const auto iter = parent->live.find(name); iter != parent->live.end()) {
    if (iter->second.is_dir) {
      return make_status(Code::kIoError, "EISDIR");
    }
  } else {
    (void)impl_->create_file_locked(*parent, name);
  }
  impl_->locks_.insert(norm);
  return Status{};
}

}  // namespace vesta::fs
