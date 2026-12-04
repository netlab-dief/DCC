#pragma once

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <exception>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <thread>

namespace cam {
using EnqueueClock = std::chrono::steady_clock;
inline constexpr auto tx_enqueue_timeout = std::chrono::milliseconds(50);
inline constexpr auto tx_enqueue_retry = std::chrono::milliseconds(5);

// Cancellation is only raised before an enqueue attempt. A successful send
// must still be accounted, even if shutdown is requested immediately after it.
class EnqueueCancelled final : public std::exception {
public:
    const char* what() const noexcept override { return "CAM enqueue cancelled"; }
};

inline void check_enqueue_deadline(const std::atomic<bool>& stopping, EnqueueClock::time_point deadline) {
    if (stopping.load()) throw EnqueueCancelled{};
    if (EnqueueClock::now() >= deadline)
        throw std::runtime_error("CAM driver enqueue timed out");
}

// Datagram writes are atomic: retry interrupted or buffer-exhausted attempts.
// Never retry a short write or another error with an uncertain outcome.
inline bool try_send_datagram(int fd, const void* data, std::size_t size,
                              const sockaddr* destination, socklen_t address_size) {
    const auto written = sendto(fd, data, size, MSG_DONTWAIT, destination, address_size);
    if (written >= 0) {
        if (static_cast<std::size_t>(written) != size)
            throw std::runtime_error("Incomplete CAM driver enqueue");
        return true;
    }
    const int error = errno;
    if (error == EAGAIN || error == EWOULDBLOCK || error == ENOBUFS || error == EINTR) return false;
    throw std::runtime_error("CAM send: " + std::string(std::strerror(error)));
}

// Each attempt acquires/releases the radio lock itself and rechecks DCC and CAM
// validity under that lock. All retry waits happen here, outside the lock.
// Recheck this deadline inside the attempt after acquiring the radio lock too.
template<class Attempt>
void enqueue_with_retry(const std::atomic<bool>& stopping, Attempt&& attempt,
                        EnqueueClock::duration timeout = tx_enqueue_timeout) {
    const auto deadline = EnqueueClock::now() + timeout;
    while (true) {
        check_enqueue_deadline(stopping, deadline);
        if (attempt(deadline)) return;
        check_enqueue_deadline(stopping, deadline);
        const auto remaining = deadline - EnqueueClock::now();
        if (remaining > EnqueueClock::duration::zero())
            std::this_thread::sleep_for(std::min(EnqueueClock::duration(tx_enqueue_retry), remaining));
    }
}
} // namespace cam
