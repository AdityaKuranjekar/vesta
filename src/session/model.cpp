// session_model: stub until T100
#include "vesta/session/model.h"

namespace vesta::session {

Result<SessionState> apply(const std::optional<SessionState>&, bool, const Mutation&, int64_t,
                           const Limits&) {
  unimplemented("apply");
}
SessionState prune(SessionState, uint32_t) { unimplemented("prune"); }
std::string encode_wal_payload(const Mutation&, const MutationResult&, int64_t) {
  unimplemented("encode_wal_payload");
}
Result<WalEntry> decode_wal_payload(std::string_view) { unimplemented("decode_wal_payload"); }
std::string_view lifecycle_name(Lifecycle) { unimplemented("lifecycle_name"); }
Result<Lifecycle> parse_lifecycle(std::string_view) { unimplemented("parse_lifecycle"); }

}  // namespace vesta::session
