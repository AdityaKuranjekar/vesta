// apply_test: INV-6 session transitions, replay and retention
#include <gtest/gtest.h>

#include <limits>
#include <random>

#include "support/ref_model.h"

namespace {

using namespace vesta;
using namespace vesta::session;

Mutation mutation(Mutation::Kind kind, uint64_t pre = 0) {
  Mutation m;
  m.kind = kind;
  m.tenant = "tenant";
  m.session = "session";
  m.expected_version = pre;
  return m;
}

TEST(INV_6, Create) {
  auto m = mutation(Mutation::Kind::kCreate, 1);
  EXPECT_EQ(apply({}, false, m, 1, {}).error().code, Code::kVersionConflict);
  m.expected_version = 0;
  auto created = apply({}, false, m, -42, {});
  ASSERT_TRUE(created);
  ASSERT_EQ(created->versions.size(), 1U);
  const auto& v = *created->versions.back();
  EXPECT_EQ(v.version, 1U);
  EXPECT_EQ(v.lifecycle, Lifecycle::kIdle);
  EXPECT_FALSE(v.expected_resume_at_ms);
  EXPECT_EQ(v.updated_at_ms, -42);
  EXPECT_TRUE(v.state.empty());
  EXPECT_EQ(apply(*created, false, m, 1, {}).error().code, Code::kAlreadyExists);
}

void check_patch_order() {
  const auto created = apply({}, false, mutation(Mutation::Kind::kCreate), 0, {}).value();
  auto commit = mutation(Mutation::Kind::kCommit, 1);
  commit.patches = {{Patch::Kind::kAppend, "key", Item{"first"}},
                    {Patch::Kind::kSet, "key", Item{"second"}},
                    {Patch::Kind::kAppend, "key", Item{"third"}},
                    {Patch::Kind::kDeleteKey, "missing", {}}};
  auto updated = apply(created, false, commit, 1, {});
  ASSERT_TRUE(updated);
  EXPECT_EQ(updated->versions.front(), created.versions.front());
  EXPECT_TRUE(created.versions.back()->state.empty());
  const auto& items = updated->versions.back()->state.at("key");
  ASSERT_EQ(items.size(), 2U);
  EXPECT_EQ(std::get<std::string>(items[0].v), "second");
  EXPECT_EQ(std::get<std::string>(items[1].v), "third");

  Limits limits;
  limits.blob_inline_threshold = 5;
  EXPECT_EQ(apply(created, false, commit, 1, limits).error().code, Code::kLimitExceeded);
  limits.blob_inline_threshold = 6;
  limits.max_session_bytes = 14;
  EXPECT_TRUE(apply(created, false, commit, 1, limits));
  limits.max_session_bytes = 13;
  EXPECT_EQ(apply(created, false, commit, 1, limits).error().code, Code::kLimitExceeded);
}

TEST(INV_6, Checkpoints) {
  const auto created = apply({}, false, mutation(Mutation::Kind::kCreate), 0, {}).value();
  auto commit = mutation(Mutation::Kind::kCommit, 1);
  EXPECT_EQ(apply(created, false, commit, 1, {}).error().code, Code::kInvalidArgument);
  commit.checkpoint = CheckpointAction{CheckpointAction::Kind::kBind, "saved"};
  const auto bound = apply(created, false, commit, 1, {}).value();
  EXPECT_EQ(bound.checkpoints.at("saved"), 2U);
  commit.expected_version = 2;
  EXPECT_EQ(apply(bound, false, commit, 2, {}).error().code, Code::kAlreadyExists);
  commit.checkpoint->kind = CheckpointAction::Kind::kDrop;
  EXPECT_EQ(apply(created, false, commit, 2, {}).error().current_version, 1U);
  const auto dropped = apply(bound, false, commit, 2, {}).value();
  EXPECT_TRUE(dropped.checkpoints.empty());
  commit.expected_version = 3;
  EXPECT_EQ(apply(dropped, false, commit, 3, {}).error().code, Code::kNotFound);
}

void check_retention_boundary() {
  auto state = apply({}, false, mutation(Mutation::Kind::kCreate), 0, {}).value();
  auto commit = mutation(Mutation::Kind::kCommit, 1);
  commit.checkpoint = CheckpointAction{CheckpointAction::Kind::kBind, "saved"};
  state = apply(state, false, commit, 1, {}).value();
  commit.checkpoint.reset();
  commit.patches = {{Patch::Kind::kDeleteKey, "missing", {}}};
  for (uint64_t pre = 2; pre < 5; ++pre) {
    commit.expected_version = pre;
    state = apply(state, false, commit, 0, {}).value();
  }
  EXPECT_EQ(state.versions.size(), 5U);
  state = prune(std::move(state), 2);
  ASSERT_EQ(state.versions.size(), 3U);
  EXPECT_EQ(state.versions[0]->version, 2U);
  EXPECT_EQ(state.versions[1]->version, 4U);
  EXPECT_EQ(state.versions[2]->version, 5U);
  commit.expected_version = 5;
  commit.checkpoint = CheckpointAction{CheckpointAction::Kind::kDrop, "saved"};
  state = prune(apply(state, false, commit, 0, {}).value(), 2);
  ASSERT_EQ(state.versions.size(), 2U);
  EXPECT_EQ(state.versions[0]->version, 5U);
  EXPECT_EQ(state.versions[1]->version, 6U);
}

TEST(INV_6, Tombstone) {
  const auto create = mutation(Mutation::Kind::kCreate);
  const auto created = apply({}, false, create, 0, {}).value();
  const auto removed = apply(created, false, mutation(Mutation::Kind::kDelete, 1), 1, {}).value();
  EXPECT_TRUE(removed.versions.empty());
  EXPECT_TRUE(removed.checkpoints.empty());
  EXPECT_EQ(apply(removed, true, create, 2, {}).error().code, Code::kAlreadyExists);
  EXPECT_EQ(apply({}, true, mutation(Mutation::Kind::kDelete, 2), 2, {}).error().code,
            Code::kNotFound);
}

TEST(INV_6, LifecycleNoTimerMutation) {
  const auto created = apply({}, false, mutation(Mutation::Kind::kCreate), 0, {}).value();
  auto m = mutation(Mutation::Kind::kSetLifecycle, 1);
  m.lifecycle = Lifecycle::kWaitingTool;
  m.expected_resume_at_ms = 2;
  const auto waiting = apply(created, false, m, 1, {}).value();
  auto commit = mutation(Mutation::Kind::kCommit, 2);
  commit.patches = {{Patch::Kind::kDeleteKey, "missing", {}}};
  const auto late = apply(waiting, false, commit, 5000, {}).value();
  EXPECT_EQ(late.versions.back()->lifecycle, Lifecycle::kWaitingTool);
  EXPECT_EQ(late.versions.back()->expected_resume_at_ms, 2);
  m.expected_version = 3;
  m.lifecycle = Lifecycle::kRunning;
  m.expected_resume_at_ms.reset();
  const auto running = apply(late, false, m, -10, {}).value();
  EXPECT_EQ(running.versions.back()->lifecycle, Lifecycle::kRunning);
  EXPECT_FALSE(running.versions.back()->expected_resume_at_ms);
}

TEST(INV_6, VersionExhaustion) {
  const auto max = std::numeric_limits<uint64_t>::max();
  Version head;
  head.version = max - 1;
  const SessionState state{{std::make_shared<const Version>(head)}, {}};
  auto m = mutation(Mutation::Kind::kSetLifecycle, max - 1);
  m.lifecycle = Lifecycle::kComplete;
  const auto exhausted = apply(state, false, m, 0, {}).value();
  EXPECT_EQ(exhausted.versions.back()->version, max);
  EXPECT_EQ(apply(exhausted, false, mutation(Mutation::Kind::kDelete, max), 0, {}).error().code,
            Code::kLimitExceeded);
}

void check_wal_payload() {
  auto m = mutation(Mutation::Kind::kCommit, std::numeric_limits<uint64_t>::max() - 1);
  m.op_id[15] = std::byte{0xba};
  m.request_fingerprint[0] = std::byte{0xf0};
  m.patches = {{Patch::Kind::kSet, "k\n\"", Item{std::string("\0\xff", 2)}},
               {Patch::Kind::kAppend, "k\n\"", Item{BlobRef{{}, 65536}}}};
  m.checkpoint = CheckpointAction{CheckpointAction::Kind::kBind, "saved"};
  const MutationResult result{m.expected_version + 1, 7};
  const auto text = encode_wal_payload(m, result, -1);
  EXPECT_EQ(
      text,
      R"({"checkpoint":{"action":"bind","name":"saved"},"expected_version":"18446744073709551614","kind":"COMMIT","operation_id":"000000000000000000000000000000ba","patches":[{"key":"k\n\"","kind":"set","value":{"inline":"AP8="}},{"key":"k\n\"","kind":"append","value":{"blob":"0000000000000000000000000000000000000000000000000000000000000000","length":"65536"}}],"request_fingerprint":"f000000000000000000000000000000000000000000000000000000000000000","session_id":"session","tenant_id":"tenant","updated_at":-1,"version":"18446744073709551615","wal_seq":"7"})");
  const auto decoded = decode_wal_payload(text);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(encode_wal_payload(decoded->m, decoded->r, decoded->now_ms), text);
  EXPECT_EQ(decoded->m.op_id, m.op_id);
  EXPECT_EQ(decoded->m.request_fingerprint, m.request_fingerprint);
  EXPECT_EQ(decoded->r.version, result.version);
  EXPECT_EQ(decoded->r.wal_seq, result.wal_seq);
  EXPECT_EQ(decoded->now_ms, -1);
  auto bad = text;
  bad.replace(bad.find("AP8="), 4, "AP9=");
  EXPECT_EQ(decode_wal_payload(bad).error().code, Code::kCorruption);
  EXPECT_FALSE(decode_wal_payload(text + " "));
}

TEST(INV_6, PatchOrder) {
  check_wal_payload();
  check_patch_order();
}

void check_seeded_replay() {
  constexpr uint32_t seed = 0x100;
  std::mt19937 random(seed);
  std::array<test::RefModel, 64> models;
  std::array<std::optional<SessionState>, 64> sessions;
  std::array<bool, 64> tombstones{};
  for (unsigned i = 0; i < 10'000; ++i) {
    SCOPED_TRACE(i);
    const auto index = random() % models.size();
    auto& model = models[index];
    auto& live = sessions[index];
    auto& tombstoned = tombstones[index];
    const auto head = live ? live->versions.back()->version : 0;
    auto m = mutation(Mutation::Kind::kCommit, head + (random() % 9 == 0));
    if (head == 0) {
      m.kind = Mutation::Kind::kCreate;
      if (random() % 3 == 0) {
        m.kind = Mutation::Kind::kDelete;
      }
    } else if (random() % 401 == 0) {
      m.kind = Mutation::Kind::kDelete;
    } else if (random() % 5 == 0) {
      m.kind = Mutation::Kind::kSetLifecycle;
      m.lifecycle = static_cast<Lifecycle>(random() % 4);
      if (m.lifecycle == Lifecycle::kWaitingTool && random() % 2 == 0) {
        m.expected_resume_at_ms = i - int64_t{10};
      }
    } else {
      const auto count = random() % 4;
      for (unsigned p = 0; p < count; ++p) {
        Patch patch;
        patch.kind = static_cast<Patch::Kind>(random() % 3);
        patch.key = std::to_string(random() % 8);
        if (patch.kind != Patch::Kind::kDeleteKey) {
          patch.value = Item{std::string(1, static_cast<char>(random() % 256))};
        }
        m.patches.push_back(std::move(patch));
      }
      if (random() % 3 == 0) {
        m.checkpoint = CheckpointAction{static_cast<CheckpointAction::Kind>(random() % 2),
                                        std::to_string(random() % 8)};
      }
    }
    const int64_t now = 10'000 - i;
    const auto code = model.replay(m, now);
    auto transitioned = apply(live, tombstoned, m, now, {});
    ASSERT_EQ(transitioned ? Code::kOk : transitioned.error().code, code);
    if (transitioned) {
      const auto replay = decode_wal_payload(encode_wal_payload(m, {head + 1, i + 1}, now));
      ASSERT_TRUE(replay);
      transitioned = apply(live, tombstoned, replay->m, replay->now_ms, {});
      ASSERT_TRUE(transitioned);
      if (m.kind == Mutation::Kind::kDelete) {
        live.reset();
        tombstoned = true;
      } else {
        live = prune(std::move(*transitioned), 3);
      }
    }
    model.retain(3);
    ASSERT_EQ(tombstoned, model.tombstoned);
    if (!live) {
      ASSERT_TRUE(model.versions.empty());
      ASSERT_TRUE(model.checkpoints.empty());
      continue;
    }
    ASSERT_EQ(live->checkpoints, model.checkpoints);
    ASSERT_EQ(live->versions.size(), model.versions.size());
    size_t position = 0;
    for (const auto& [number, expected] : model.versions) {
      const auto& actual = *live->versions[position++];
      ASSERT_EQ(actual.version, number);
      EXPECT_EQ(actual.lifecycle, expected.lifecycle);
      EXPECT_EQ(actual.updated_at_ms, expected.updated_at_ms);
      EXPECT_EQ(actual.expected_resume_at_ms, expected.expected_resume_at_ms);
      ASSERT_EQ(actual.state.size(), expected.state.size());
      for (const auto& [key, items] : expected.state) {
        ASSERT_TRUE(actual.state.contains(key));
        const auto& actual_items = actual.state.at(key);
        ASSERT_EQ(actual_items.size(), items.size());
        for (size_t j = 0; j < items.size(); ++j) {
          EXPECT_EQ(std::get<std::string>(actual_items[j].v), std::get<std::string>(items[j].v));
        }
      }
    }
  }
}

TEST(INV_6, RetentionBoundary) {
  check_retention_boundary();
  check_seeded_replay();
}

}
