#include "mcp/transport/TokenFile.h"

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>

#ifdef _WIN32
#include <fstream>
#include <process.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace mcp {

namespace {

#ifdef _WIN32
int processId()
{
  return _getpid();
}

// Windows has no POSIX mode bits; the file inherits the folder's ACL.
// Removes the file it created when writing fails.
bool writeNewFile(const std::string& path, const std::string& content, std::string *error)
{
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << content;
  out.close();
  if (!out) {
    *error = "cannot write " + path;
    std::error_code ignored;
    fs::remove(path, ignored);
    return false;
  }
  return true;
}
#else
int processId()
{
  return static_cast<int>(getpid());
}

// Creates `path` (must not exist) with mode 0600 and writes `content`.
// Removes the file it created when writing fails.
bool writeNewFile(const std::string& path, const std::string& content, std::string *error)
{
  const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) {
    *error = "cannot create " + path + ": " + std::strerror(errno);
    return false;
  }
  size_t written = 0;
  while (written < content.size()) {
    const ssize_t n = write(fd, content.data() + written, content.size() - written);
    if (n < 0) {
      if (errno == EINTR) continue;
      *error = "cannot write " + path + ": " + std::strerror(errno);
      close(fd);
      unlink(path.c_str());
      return false;
    }
    written += static_cast<size_t>(n);
  }
  if (close(fd) != 0) {
    *error = "cannot write " + path + ": " + std::strerror(errno);
    unlink(path.c_str());
    return false;
  }
  return true;
}
#endif

// Quotes `text` for a POSIX shell: '...' with each ' written as '\''.
std::string shellQuote(const std::string& text)
{
  std::string quoted = "'";
  for (const char c : text) {
    if (c == '\'') quoted += "'\\''";
    else quoted += c;
  }
  return quoted + "'";
}

}  // namespace

bool writeTokenFile(const std::string& path, const std::string& token, std::string *error)
{
  const std::string temp = path + ".tmp." + std::to_string(processId());
  // On failure writeNewFile removes what it created, and only that: an
  // existing file at `temp` (O_EXCL refused it) is not ours to delete.
  if (!writeNewFile(temp, token + "\n", error)) return false;
  std::error_code ec;
  fs::rename(temp, path, ec);
  if (ec) {
    *error = "cannot rename " + temp + " to " + path + ": " + ec.message();
    std::error_code ignored;
    fs::remove(temp, ignored);
    return false;
  }
  return true;
}

void removeTokenFile(const std::string& path)
{
  std::error_code ignored;
  fs::remove(path, ignored);
}

std::string claudeCommandWithTokenFile(const std::string& url, const std::string& tokenFile)
{
  return "claude mcp add --transport http openscad " + url + " --header \"Authorization: Bearer $(cat " +
         shellQuote(tokenFile) + ")\"";
}

}  // namespace mcp
