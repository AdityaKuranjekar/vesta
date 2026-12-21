// examples/cpp/embedded_engine.cpp: embed the Vesta storage engine in a C++ process; run `init` then `resume` in separate processes
// SPEC: spec.md#storage-engine

#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <string_view>
#include <optional>
#include <string>
#include <utility>

#include "vesta/fs/fs.h"
#include "vesta/session/model.h"
#include "vesta/storage/engine.h"
#include "vesta/storage/manifest.h"

namespace {

using vesta::Result;
using vesta::session::Mutation;
using vesta::session::MutationResult;

constexpr const char* kTenant = "example";
constexpr const char* kSession = "notes";

Mutation make_mutation(Mutation::Kind kind, uint64_t expected_version, uint64_t op_number,
                       std::string text = {}) {
  Mutation m;
  m.kind = kind;
  m.tenant = kTenant;
  m.session = kSession;
  m.expected_version = expected_version;
  std::memcpy(m.op_id.data(), &op_number, sizeof(op_number));
  std::memcpy(m.request_fingerprint.data(), &op_number, sizeof(op_number));
  if (kind == Mutation::Kind::kCommit) {
    m.patches.push_back(vesta::session::Patch{vesta::session::Patch::Kind::kAppend, "lines",
                                              vesta::session::Item{std::move(text)}});
  }
  return m;
}

Result<MutationResult> submit_and_wait(vesta::storage::Engine& engine, Mutation mutation) {
  std::promise<Result<MutationResult>> reply;
  auto answer = reply.get_future();
  engine.submit(std::move(mutation),
                [&reply](Result<MutationResult> r) { reply.set_value(std::move(r)); });
  return answer.get();
}

std::expected<std::unique_ptr<vesta::storage::Engine>, std::string> open_engine(vesta::fs::Fs& fs,
                                                                               const std::string& dir) {
  vesta::storage::Options options;
  options.dir = dir;
  auto opened = vesta::storage::Engine::open(fs, options);
  if (!opened) return std::unexpected(opened.error().msg);
  return std::move(*opened);
}

int fail(const std::string& what, const std::string& detail) {
  std::cerr << what << ": " << detail << '\n';
  return 1;
}

int init(vesta::fs::Fs& fs, const std::string& dir) {
  std::filesystem::create_directories(dir);
  auto uuid = vesta::fs::random_uuid();
  if (!uuid) return fail("uuid", std::string(vesta::code_name(uuid.error().code)));
  if (auto status = vesta::storage::format_store(fs, dir, *uuid); !status.ok()) {
    return fail("format", std::string(vesta::code_name(status.code)) + " " + status.msg);
  }
  auto opened = open_engine(fs, dir);
  if (!opened) return fail("open", opened.error());
  auto& engine = **opened;
  auto created = submit_and_wait(engine, make_mutation(Mutation::Kind::kCreate, 0, 1));
  if (!created) return fail("create", std::string(vesta::code_name(created.error().code)));
  uint64_t version = created->version;
  for (uint64_t n = 1; n <= 3; ++n) {
    auto reply = submit_and_wait(
        engine, make_mutation(Mutation::Kind::kCommit, version, 1 + n, "line " + std::to_string(n)));
    if (!reply) return fail("commit", std::string(vesta::code_name(reply.error().code)));
    version = reply->version;
    std::cout << "committed line " << n << " at version " << version << " (wal_seq " << reply->wal_seq
              << ")\n";
  }
  return 0;
}

int resume(vesta::fs::Fs& fs, const std::string& dir) {
  auto opened = open_engine(fs, dir);
  if (!opened) return fail("reopen", opened.error());
  auto& engine = **opened;
  auto head = engine.get(kTenant, kSession, std::nullopt, std::nullopt);
  if (!head) return fail("get", std::string(vesta::code_name(head.error().code)));
  std::cout << "recovered version " << head->version << " after restart\n";
  auto reply = submit_and_wait(engine, make_mutation(Mutation::Kind::kCommit, head->version,
                                                     1000 + head->version, "line after restart"));
  if (!reply) return fail("commit", std::string(vesta::code_name(reply.error().code)));
  std::cout << "committed after restart at version " << reply->version << '\n';
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3 || (std::string_view(argv[1]) != "init" && std::string_view(argv[1]) != "resume")) {
    std::cerr << "usage: " << argv[0] << " init|resume <store-dir>\n";
    return 2;
  }
  auto fs = vesta::fs::make_posix_fs();
  const std::string dir = argv[2];
  return std::string_view(argv[1]) == "init" ? init(*fs, dir) : resume(*fs, dir);
}
