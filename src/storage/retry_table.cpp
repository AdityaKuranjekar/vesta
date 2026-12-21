// retry_table: stub until T101c
#include "vesta/storage/retry_table.h"

namespace vesta::storage {

struct RetryTable::Impl {};

RetryTable::RetryTable() : impl_(std::make_unique<Impl>()) {}
RetryTable::RetryTable(const RetryTable&) : impl_(std::make_unique<Impl>()) {}
RetryTable& RetryTable::operator=(const RetryTable&) { return *this; }
RetryTable::RetryTable(RetryTable&&) noexcept = default;
RetryTable& RetryTable::operator=(RetryTable&&) noexcept = default;
RetryTable::~RetryTable() = default;
std::pair<Hit, std::optional<session::MutationResult>> RetryTable::lookup(
    const std::string&, const OpId&, const Fingerprint&) const {
  unimplemented("RetryTable::lookup");
}
void RetryTable::insert(const std::string&, const OpId&, const Fingerprint&,
                        const session::MutationResult&, uint64_t) {
  unimplemented("RetryTable::insert");
}
void RetryTable::join_pending(const OpId&, std::function<void(Result<session::MutationResult>)>) {
  unimplemented("RetryTable::join_pending");
}
void RetryTable::expire_through(uint64_t) { unimplemented("RetryTable::expire_through"); }
size_t RetryTable::size() const { unimplemented("RetryTable::size"); }

}  // namespace vesta::storage
