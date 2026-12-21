// schema: stub until T059
#include "vesta/net/schema.h"

namespace vesta::net {

Result<Op> parse_op(const JsonValue&) { unimplemented("parse_op"); }
Result<session::Mutation> request_to_mutation(const JsonValue&, std::string_view,
                                              std::string_view) {
  unimplemented("request_to_mutation");
}
std::string encode_error(const Status&) { unimplemented("encode_error"); }
std::string encode_mutation_ok(const session::MutationResult&) {
  unimplemented("encode_mutation_ok");
}
std::string encode_get_ok(const session::Version&) { unimplemented("encode_get_ok"); }
std::string encode_blob_slice(std::string_view) { unimplemented("encode_blob_slice"); }
std::string encode_health(bool) { unimplemented("encode_health"); }

}  // namespace vesta::net
