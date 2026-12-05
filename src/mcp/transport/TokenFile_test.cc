#include "mcp/transport/TokenFile.h"

#include <catch2/catch_all.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "mcp/testing/TempDir.h"

namespace fs = std::filesystem;

namespace {

std::string readFile(const fs::path& path)
{
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

size_t entryCount(const fs::path& dir)
{
  return static_cast<size_t>(std::distance(fs::directory_iterator(dir), fs::directory_iterator()));
}

}  // namespace

TEST_CASE("token file is written owner-only, replaced in one step and removed", "[mcp][tokenfile]")
{
  mcp::testing::TempDir dir;
  const fs::path path = dir.path / "token";
  std::string error;

  REQUIRE(mcp::writeTokenFile(path.string(), "first", &error));
  REQUIRE(readFile(path) == "first\n");
#ifndef _WIN32
  REQUIRE(fs::status(path).permissions() == (fs::perms::owner_read | fs::perms::owner_write));
#endif
  REQUIRE(entryCount(dir.path) == 1);  // no temporary file left behind

  // An existing file, even world-readable, is replaced rather than rewritten in place.
  fs::permissions(path, fs::perms::all, fs::perm_options::replace);
  REQUIRE(mcp::writeTokenFile(path.string(), "second", &error));
  REQUIRE(readFile(path) == "second\n");
#ifndef _WIN32
  REQUIRE(fs::status(path).permissions() == (fs::perms::owner_read | fs::perms::owner_write));
#endif
  REQUIRE(entryCount(dir.path) == 1);

  mcp::removeTokenFile(path.string());
  REQUIRE_FALSE(fs::exists(path));
  mcp::removeTokenFile(path.string());  // already gone: no error
}

TEST_CASE("token file write fails cleanly when the folder is missing", "[mcp][tokenfile]")
{
  mcp::testing::TempDir dir;
  std::string error;
  REQUIRE_FALSE(mcp::writeTokenFile((dir.path / "missing" / "token").string(), "t", &error));
  REQUIRE_FALSE(error.empty());
  REQUIRE(entryCount(dir.path) == 0);
}

TEST_CASE("claude command reads the token from the file", "[mcp][tokenfile]")
{
  REQUIRE(mcp::claudeCommandWithTokenFile("http://127.0.0.1:7645/mcp", "/run/token") ==
          "claude mcp add --transport http openscad http://127.0.0.1:7645/mcp"
          " --header \"Authorization: Bearer $(cat '/run/token')\"");
  REQUIRE(mcp::claudeCommandWithTokenFile("http://x/mcp", "/tmp/it's") ==
          "claude mcp add --transport http openscad http://x/mcp"
          " --header \"Authorization: Bearer $(cat '/tmp/it'\\''s')\"");
}
