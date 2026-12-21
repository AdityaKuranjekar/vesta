// vestactl_test: vestactl health, stats and snapshot against a real daemon and store
#include <gtest/gtest.h>

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "support/client.h"
#include "vesta/storage/manifest.h"

namespace {

struct Result {
  int code = -1;
  std::string out;
};

Result run(const std::string& args) {
  const std::string cmd = std::string(VESTA_VESTACTL_PATH) + " " + args + " 2>/dev/null";
  Result result;
  FILE* pipe = ::popen(cmd.c_str(), "r");
  if (pipe == nullptr) return result;
  std::array<char, 512> buf{};
  while (std::fgets(buf.data(), static_cast<int>(buf.size()), pipe) != nullptr) result.out += buf.data();
  const int status = ::pclose(pipe);
  result.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  return result;
}

std::string write_token(const std::string& dir, const std::string& token) {
  const auto path = dir + "/token";
  std::ofstream(path) << token << "\n";
  return path;
}

}  // namespace

TEST(IT_VESTACTL, HealthStatsSnapshot) {
  {
    vesta::test::Daemon daemon;
    const auto addr = "127.0.0.1:" + std::to_string(daemon.port());
    const auto token = write_token(daemon.dir(), "test-secret");
    const auto base = "--addr " + addr + " --tenant acme --token-file " + token;

    const auto health = run("health " + base);
    EXPECT_EQ(health.code, 0);
    EXPECT_EQ(vesta::test::status_of(health.out), "OK");
    EXPECT_NE(health.out.find("\"ready\":true"), std::string::npos);

    const auto stats = run("stats " + base);
    EXPECT_EQ(stats.code, 0);
    EXPECT_EQ(vesta::test::status_of(stats.out), "OK");
    EXPECT_NE(stats.out.find("\"commits\""), std::string::npos);

    const auto bad_token = write_token(daemon.dir(), "wrong");
    const auto denied = run("health --addr " + addr + " --tenant acme --token-file " + bad_token);
    EXPECT_NE(denied.code, 0);
  }

  EXPECT_EQ(run("bogus").code, 2);

  auto root = std::filesystem::temp_directory_path() / "vesta-ctl-XXXXXX";
  std::string pattern = root.string();
  const std::string dir = ::mkdtemp(pattern.data());
  const auto store = dir + "/store";
  auto fs = vesta::fs::make_posix_fs();
  ASSERT_TRUE(fs->mkdir(store).ok());
  std::array<std::byte, 16> uuid{};
  uuid[0] = std::byte{7};
  ASSERT_TRUE(vesta::storage::format_store(*fs, store, uuid).ok());

  const auto snap = run("snapshot --dir " + store);
  EXPECT_EQ(snap.code, 0);
  EXPECT_EQ(vesta::test::status_of(snap.out), "OK");
  EXPECT_TRUE(std::filesystem::exists(store + "/snapshot"));

  EXPECT_NE(run("snapshot --dir " + dir + "/missing").code, 0);
  std::error_code ignored;
  std::filesystem::remove_all(dir, ignored);
}
