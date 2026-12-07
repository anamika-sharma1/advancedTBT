#pragma once

// Minimal UDP unicast/multicast socket setup for the publisher and receiver.

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

namespace net {

inline bool isMulticast(const std::string& ip) {
    in_addr a{};
    if (::inet_pton(AF_INET, ip.c_str(), &a) != 1) return false;
    return IN_MULTICAST(ntohl(a.s_addr));
}

inline sockaddr_in makeAddr(const std::string& ip, unsigned short port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port   = htons(port);
    if (::inet_pton(AF_INET, ip.c_str(), &a.sin_addr) != 1)
        throw std::runtime_error("bad IPv4 address: " + ip);
    return a;
}

// Sender. For multicast: TTL 1 (stay on the local network) and loopback on,
// so a receiver on the same machine also gets the packets.
inline int makeSender(const std::string& ip, const std::string& iface) {
    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) throw std::runtime_error("socket() failed");
    if (isMulticast(ip)) {
        unsigned char ttl = 1, loop = 1;
        ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
        ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof loop);
        if (!iface.empty()) {
            in_addr ifa{};
            ::inet_pton(AF_INET, iface.c_str(), &ifa);
            ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &ifa, sizeof ifa);
        }
    }
    int sndbuf = 8 << 20;
    ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof sndbuf);
    return fd;
}

// Receiver. For multicast: bind to the port on INADDR_ANY and join the
// group on `iface` (empty = let the kernel pick).
// A large SO_RCVBUF absorbs bursts; the kernel caps it at net.core.rmem_max.
inline int makeReceiver(const std::string& ip, unsigned short port, const std::string& iface,
                        bool nonBlocking) {
    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) throw std::runtime_error("socket() failed");

    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

    int rcvbuf = 64 << 20;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf);
    socklen_t sl = sizeof rcvbuf;
    ::getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, &sl);
    std::printf("socket receive buffer: %d KB%s\n", rcvbuf / 1024,
                rcvbuf < (16 << 20) ? "  (raise net.core.rmem_max for bursty feeds)" : "");

    const bool mcast = isMulticast(ip);
    sockaddr_in local = makeAddr(mcast ? "0.0.0.0" : ip, port);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&local), sizeof local) != 0)
        throw std::runtime_error("bind() failed: " + std::string(std::strerror(errno)));

    if (mcast) {
        ip_mreq mreq{};
        ::inet_pton(AF_INET, ip.c_str(), &mreq.imr_multiaddr);
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        if (!iface.empty()) ::inet_pton(AF_INET, iface.c_str(), &mreq.imr_interface);
        if (::setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof mreq) != 0)
            throw std::runtime_error("IP_ADD_MEMBERSHIP failed: " + std::string(std::strerror(errno)));
    }

    if (nonBlocking) {
        ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    } else {
        timeval tv{0, 200'000};  // 200 ms, so the loop can notice idle timeouts
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    }
    return fd;
}

}  // namespace net
