#include "coop_http.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <netdb.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace coop::platform {
namespace {

struct Url {
    bool https = false;
    std::string host, port, path;
};

bool Crack(const std::string& url, Url& out) {
    size_t at = 0;
    if (url.compare(0, 8, "https://") == 0) out.https = true, at = 8;
    else if (url.compare(0, 7, "http://") == 0) at = 7;
    else return false;
    size_t slash = url.find('/', at);
    std::string authority = url.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
    out.path = slash == std::string::npos ? "/" : url.substr(slash);
    size_t colon = authority.rfind(':');
    out.host = colon == std::string::npos ? authority : authority.substr(0, colon);
    out.port = colon == std::string::npos ? (out.https ? "443" : "80") : authority.substr(colon + 1);
    return !out.host.empty();
}

int Connect(const Url& u, int timeoutMs) {
    addrinfo hints{}, *list = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(u.host.c_str(), u.port.c_str(), &hints, &list) != 0) return -1;
    int fd = -1;
    for (addrinfo* a = list; a && fd < 0; a = a->ai_next) {
        int s = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, a->ai_protocol);
        if (s < 0) continue;
        int flags = fcntl(s, F_GETFL, 0);
        fcntl(s, F_SETFL, flags | O_NONBLOCK);
        int rc = connect(s, a->ai_addr, a->ai_addrlen);
        if (rc != 0 && errno == EINPROGRESS) {
            pollfd p{s, POLLOUT, 0};
            int err = 0;
            socklen_t len = sizeof(err);
            if (poll(&p, 1, timeoutMs) == 1 && getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0) rc = 0;
        }
        if (rc != 0) {
            close(s);
            continue;
        }
        fcntl(s, F_SETFL, flags);
        fd = s;
    }
    freeaddrinfo(list);
    return fd;
}

void Timeouts(int fd, int ms) {
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

SSL_CTX* Context() {
    static SSL_CTX* ctx = [] {
        SSL_CTX* c = SSL_CTX_new(TLS_client_method());
        if (!c) return c;
        SSL_CTX_set_min_proto_version(c, TLS1_2_VERSION);
        SSL_CTX_set_default_verify_paths(c);  // the system's certificate store
        SSL_CTX_set_verify(c, SSL_VERIFY_PEER, nullptr);
        return c;
    }();
    return ctx;
}

// one connection, plain or TLS
struct Line {
    int fd = -1;
    SSL* ssl = nullptr;
    ~Line() {
        if (ssl) SSL_free(ssl);
        if (fd >= 0) close(fd);
    }
    bool Tls(const std::string& host) {
        SSL_CTX* ctx = Context();
        if (!ctx || !(ssl = SSL_new(ctx))) return false;
        SSL_set_tlsext_host_name(ssl, host.c_str());
        SSL_set1_host(ssl, host.c_str());  // the certificate must be this host's
        SSL_set_fd(ssl, fd);
        return SSL_connect(ssl) == 1;
    }
    bool Send(const std::string& data) {
        for (size_t at = 0; at < data.size();) {
            ssize_t n = ssl ? SSL_write(ssl, data.data() + at, (int)(data.size() - at))
                            : send(fd, data.data() + at, data.size() - at, MSG_NOSIGNAL);
            if (n <= 0) return false;
            at += (size_t)n;
        }
        return true;
    }
    ssize_t Read(char* buf, size_t size) { return ssl ? SSL_read(ssl, buf, (int)size) : recv(fd, buf, size, 0); }
};

std::string Lower(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

}  // namespace

HttpAnswer Http(const std::string& method, const std::string& url, const std::string& body, const std::string& headers,
                int connectTimeoutMs, int readTimeoutMs, size_t maxBody, const std::function<bool(const char*, size_t)>& onData,
                std::atomic<int>* socketOut) {
    HttpAnswer answer;
    Url u;
    if (!Crack(url, u)) return answer;
    Line line;
    line.fd = Connect(u, connectTimeoutMs);
    if (line.fd < 0) return answer;
    if (socketOut) socketOut->store(line.fd);
    struct Forget {
        std::atomic<int>* out;
        ~Forget() {
            if (out) out->store(-1);
        }
    } forget{socketOut};
    Timeouts(line.fd, connectTimeoutMs);
    if (u.https && !line.Tls(u.host)) return answer;
    Timeouts(line.fd, readTimeoutMs);

    std::string request = method + " " + u.path + " HTTP/1.1\r\nHost: " + u.host + "\r\nUser-Agent: SA-COOP/1.0\r\nAccept: */*\r\n"
                          "Connection: close\r\n";
    if (!body.empty() || method == "POST" || method == "PUT") request += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    request += headers;  // each ends with \r\n, as WinHTTP takes them
    request += "\r\n" + body;
    if (!line.Send(request)) return answer;

    // the head, then the body: by its length, in chunks, or until the server closes
    std::string in;
    char buf[4096];
    size_t headEnd = std::string::npos;
    while (headEnd == std::string::npos) {
        ssize_t n = line.Read(buf, sizeof(buf));
        if (n <= 0) return answer;
        in.append(buf, (size_t)n);
        headEnd = in.find("\r\n\r\n");
        if (headEnd == std::string::npos && in.size() > 64 * 1024) return answer;
    }
    std::string head = Lower(in.substr(0, headEnd));
    in.erase(0, headEnd + 4);
    if (head.compare(0, 5, "http/") != 0) return answer;
    size_t space = head.find(' ');
    int status = space == std::string::npos ? 0 : atoi(head.c_str() + space + 1);
    bool chunked = head.find("transfer-encoding: chunked") != std::string::npos;
    long long length = -1;
    if (size_t at = head.find("\r\ncontent-length:"); at != std::string::npos) length = atoll(head.c_str() + at + 17);

    bool go = true;
    auto give = [&](const char* data, size_t size) {
        if (!size || !go) return;
        if (onData) go = onData(data, size);
        else {
            answer.body.append(data, size);
            if (answer.body.size() > maxBody) go = false;
        }
    };
    auto more = [&]() {
        ssize_t n = line.Read(buf, sizeof(buf));
        if (n <= 0) return false;
        in.append(buf, (size_t)n);
        return true;
    };
    bool whole = false;  // the body came to its end, not to a cut connection
    if (chunked) {
        while (go) {
            size_t eol;
            while ((eol = in.find("\r\n")) == std::string::npos)
                if (!more()) goto done;
            size_t size = (size_t)strtoull(in.c_str(), nullptr, 16);
            in.erase(0, eol + 2);
            if (size == 0) {
                whole = true;
                break;
            }
            while (in.size() < size + 2) {
                // a slow stream: hand over what is here and not wait for the chunk's end
                if (onData && !in.empty() && in.size() <= size) {
                    give(in.data(), in.size());
                    size -= in.size();
                    in.clear();
                    if (!go) goto done;
                }
                if (!more()) goto done;
            }
            give(in.data(), size);
            in.erase(0, size + 2);
        }
    } else {
        long long left = length;
        while (go) {
            size_t take = length >= 0 ? (size_t)std::min<long long>(left, (long long)in.size()) : in.size();
            give(in.data(), take);
            in.erase(0, take);
            if (length >= 0 && (left -= (long long)take) == 0) {
                whole = true;
                break;
            }
            if (!more()) {
                whole = length < 0;
                break;
            }
        }
    }
done:
    // a status with a body cut short is no answer to act on, except for a stream, which only ever ends by a cut
    answer.status = whole || onData || !go ? status : 0;
    return answer;
}

}  // namespace coop::platform
