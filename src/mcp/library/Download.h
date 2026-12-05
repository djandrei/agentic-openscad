#pragma once

#include <cstdint>
#include <string>

namespace mcp::library {

// Fetches an https:// `url` synchronously and returns the body. Redirects
// (up to 5) are followed only to https:// URLs; TLS is verified against the
// system certificates. Any other URL (http://, file://, a local path) is
// refused: callers read files inside the project themselves. The body may
// not exceed maxDownloadBytes(); the download is aborted once it would.
// Requests go through the proxy named by https_proxy / HTTPS_PROXY (an
// http:// proxy without credentials, through a CONNECT tunnel) unless
// no_proxy / NO_PROXY lists the host. Throws ToolError; for HTTP failures the
// error data carries {"status": code} so callers can try alternatives.
std::string download(const std::string& url);

// The download size limit: AGENTIC_OPENSCAD_MAX_DOWNLOAD_MB megabytes
// (a positive integer), 64 MB when unset. Throws ToolError for an invalid value.
std::uint64_t maxDownloadBytes();

// Lowercase hex SHA-256 of `data`.
std::string sha256Hex(const std::string& data);

namespace testing {
// Lets download() fetch plain http:// URLs, for tests against a loopback
// server. Off by default; nothing outside the tests turns it on.
void allowPlainHttp(bool allow);
}  // namespace testing

}  // namespace mcp::library
