#pragma once

#include <string>

namespace mcp {

// Writes `token` and a newline to `path` so that the file appears complete
// and owner-only in one step: the content goes to a new temporary file in
// the same folder, created with mode 0600 (O_EXCL, so an existing file or
// symlink is never followed), which is then renamed over `path`. Returns
// false and fills `error` on failure; no temporary file is left behind.
bool writeTokenFile(const std::string& path, const std::string& token, std::string *error);

// Removes the token file written by writeTokenFile. Failures are ignored:
// this runs on shutdown, when there is nobody left to report them to.
void removeTokenFile(const std::string& path);

// The `claude mcp add` command for `url`, with the bearer token read from
// `tokenFile` by the shell, so the token itself never reaches the logs.
std::string claudeCommandWithTokenFile(const std::string& url, const std::string& tokenFile);

}  // namespace mcp
