// Connection to a HIDWarp device: request/response matching by seq, event stream.
#pragma once
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "proto.h"

using namespace std::chrono_literals;
using ms = std::chrono::milliseconds;

// A byte stream to the device (the serial port, or an in-memory pipe in tests).
struct Transport {
    virtual ~Transport() = default;
    // > 0: bytes read; 0: nothing within the read timeout (call again); < 0: closed.
    virtual int read(uint8_t* buf, size_t n) = 0;
    // false: the device is gone.
    virtual bool write(std::span<const uint8_t> data) = 0;
};

// Non-OK status returned by the device. Transport failures are plain std::runtime_error.
struct DeviceError : std::runtime_error {
    uint8_t status;
    explicit DeviceError(uint8_t st);
};

struct Response {
    uint8_t status;
    Bytes data;
    Bytes ok() const;  // data, or throws DeviceError
};

class Device {
public:
    Device(std::unique_ptr<Transport> t, ms timeout);
    ~Device();  // stops the reader thread, which closes the port

    Response request(uint8_t type, std::span<const uint8_t> payload = {});  // sends and waits
    Bytes call(uint8_t type, std::span<const uint8_t> payload = {});        // request that must succeed
    void send_nowait(uint8_t type, std::span<const uint8_t> payload);       // seq 0: no response on success
    Hello hello();
    Status status();
    // Acknowledged reports, retried while the device reports BUSY.
    void keyboard(const std::array<uint8_t, 8>& report);
    void consumer(uint16_t usage);
    // Next event, waiting up to `wait` (nullopt on timeout); throws once the connection closed.
    std::optional<Event> next_event(ms wait);

    ms timeout;

private:
    void write(const Bytes& b);
    void retry_busy(uint8_t type, std::span<const uint8_t> payload);
    void reader();
    void dispatch(Frame f);

    std::unique_ptr<Transport> t_;
    std::mutex mu_, write_mu_;
    std::condition_variable cv_;
    std::map<uint8_t, std::optional<Frame>> pending_;
    std::deque<Event> events_;
    bool closed_ = false;
    uint8_t next_seq_ = 1;
    std::atomic<bool> stop_{false};
    std::thread rx_;
};
