// inv3_rotation_test: a batch never spans segments and the old segment is sealed before its successor exists
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "support/commit_harness.h"

namespace vesta::storage {
namespace {

size_t find_line(const std::vector<std::string>& trace, const std::string& prefix, size_t from) {
  for (size_t i = from; i < trace.size(); ++i) {
    if (trace[i].starts_with(prefix)) {
      return i;
    }
  }
  return trace.size();
}

TEST(INV_3, RotationSeal) {
  fs::CrashFs fs(3);
  test::make_dir(fs);
  FakeClock clock;
  auto options = test::manual_options(clock, 420, 4);
  std::vector<size_t> publish_marks;
  options.hooks.after_publish = [&] { publish_marks.push_back(fs.trace().size()); };
  auto engine = Engine::open(fs, options);
  ASSERT_TRUE(engine);
  size_t acked = 0;
  for (auto& m : test::random_workload(7, 24)) {
    (*engine)->submit(std::move(m), [&](auto result) { acked += result.has_value(); });
  }
  while ((*engine)->step_batch()) {
  }
  ASSERT_EQ(acked, 24U);

  const auto trace = fs.trace();
  size_t rotations = 0;
  size_t cursor = 0;
  for (;;) {
    const size_t created = find_line(trace, "open w/", cursor);
    if (created == trace.size()) {
      break;
    }
    cursor = created + 1;
    if (trace[created].find(".wal.tmp") == std::string::npos || trace[created].find("w/1.wal") !=
                                                                    std::string::npos) {
      continue;
    }
    ++rotations;
    const size_t last_write = [&] {
      size_t found = 0;
      for (size_t i = 0; i < created; ++i) {
        if (trace[i].starts_with("write w/")) {
          found = i;
        }
      }
      return found;
    }();
    const size_t sealed = find_line(trace, "sync_data w/", last_write);
    ASSERT_LT(sealed, created) << "predecessor not synced before successor creation";
    const bool published = std::ranges::any_of(publish_marks, [&](size_t mark) {
      return mark > last_write && mark <= created;
    });
    EXPECT_TRUE(published) << "predecessor batch not published before successor creation";
    const size_t renamed = find_line(trace, "rename w/", created);
    const size_t dir_synced = find_line(trace, "sync_dir w", renamed);
    const size_t first_write = find_line(trace, "write w/", dir_synced);
    EXPECT_LT(renamed, dir_synced);
    EXPECT_LT(dir_synced, first_write);
    for (size_t i = created; i < dir_synced; ++i) {
      EXPECT_FALSE(trace[i].starts_with("write w/") && trace[i].find(".wal.tmp") == std::string::npos);
    }
  }
  EXPECT_GE(rotations, 3U);

  fs.crash();
  const auto recovered = test::recover(fs);
  ASSERT_EQ(recovered.size(), 24U);
  for (size_t i = 0; i < recovered.size(); ++i) {
    EXPECT_EQ(recovered[i].seq, i + 1);
  }
}

}
}
