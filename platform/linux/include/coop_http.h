#pragma once
// The Linux build's HTTP(S) client (OpenSSL), in place of WinHTTP: one request per connection, as much as the signalling
// (ntfy) and the list of games need. No proxy is used, whatever the environment names.
#include <atomic>
#include <functional>
#include <string>

namespace coop::platform {

struct HttpAnswer {
    int status = 0;  // 0: no answer (no connection, TLS refused, timed out)
    std::string body;
};

// `url` = http(s)://host[:port]/path. With onData the body goes to it piece by piece as it arrives (a stream that never
// ends) and is not kept; it returns false to end the request. `socketOut` holds the connection's descriptor while the
// request runs (-1 otherwise): shutdown(fd, SHUT_RDWR) from another thread ends a read that waits.
HttpAnswer Http(const std::string& method, const std::string& url, const std::string& body, const std::string& headers,
                int connectTimeoutMs, int readTimeoutMs, size_t maxBody = 256 * 1024,
                const std::function<bool(const char*, size_t)>& onData = nullptr, std::atomic<int>* socketOut = nullptr);

}  // namespace coop::platform
