#include "device.h"

#include <format>

DeviceError::DeviceError(uint8_t st)
    : std::runtime_error(
          std::format("device returned {}{}", status_name(st),
                      st == KBD_ST_NOT_READY ? " (no host connected and ready on the active profile)" : "")),
      status(st) {}

Bytes Response::ok() const {
    if (status != KBD_ST_OK) throw DeviceError(status);
    return data;
}

Device::Device(std::unique_ptr<Transport> t, ms timeout) : timeout(timeout), t_(std::move(t)) {
    rx_ = std::thread([this] { reader(); });
    try {
        write({0});  // flush any partial frame on the device side
    } catch (...) {
    }
}

Device::~Device() {
    stop_ = true;
    rx_.join();
}

void Device::reader() {
    kbd_deframer_t de;
    kbd_deframer_init(&de);
    uint8_t buf[512];
    auto on_frame = [](void* ctx, uint8_t type, uint8_t seq, const uint8_t* p, size_t len) {
        static_cast<Device*>(ctx)->dispatch({type, seq, Bytes(p, p + len)});
    };
    while (!stop_) {
        int n = t_->read(buf, sizeof buf);
        if (n < 0) break;
        if (n > 0) kbd_deframer_feed(&de, buf, size_t(n), on_frame, this);
    }
    std::lock_guard lk(mu_);
    closed_ = true;  // wakes every waiter
    cv_.notify_all();
}

void Device::dispatch(Frame f) {
    std::lock_guard lk(mu_);
    if (f.type >= 0xC0) {
        events_.push_back(Event::parse(f));
    } else if (f.type & KBD_RESP_FLAG) {
        if (auto it = pending_.find(f.seq); it != pending_.end()) {
            it->second = std::move(f);
        } else if (f.seq == 0 && !f.payload.empty() && f.payload[0] != 0) {
            Event e{Event::NoWaitError};  // error for a fire-and-forget request
            e.req = f.type & 0x7F, e.status = f.payload[0];
            events_.push_back(e);
        }
    }
    cv_.notify_all();
}

void Device::write(const Bytes& b) {
    std::lock_guard lk(write_mu_);
    if (!t_->write(b)) throw std::runtime_error("writing to device failed");
}

Response Device::request(uint8_t type, std::span<const uint8_t> payload) {
    uint8_t seq;
    {
        std::lock_guard lk(mu_);
        seq = next_seq_;
        next_seq_ = seq == 255 ? 1 : seq + 1;
        pending_[seq].reset();
    }
    std::unique_lock lk(mu_, std::defer_lock);
    try {
        write(encode_frame(type, seq, payload));
        lk.lock();
        cv_.wait_for(lk, timeout, [&] { return pending_[seq].has_value() || closed_; });
    } catch (...) {
        if (!lk) lk.lock();
        pending_.erase(seq);
        throw;
    }
    auto f = std::move(pending_[seq]);
    pending_.erase(seq);
    if (!f) {
        if (closed_) throw std::runtime_error("device connection closed");
        throw std::runtime_error(std::format("no response to request 0x{:02x} within {}", type, timeout));
    }
    if (f->payload.empty()) throw std::runtime_error("empty response");
    return {f->payload[0], Bytes(f->payload.begin() + 1, f->payload.end())};
}

Bytes Device::call(uint8_t type, std::span<const uint8_t> payload) { return request(type, payload).ok(); }

void Device::send_nowait(uint8_t type, std::span<const uint8_t> payload) {
    write(encode_frame(type, 0, payload));
}

Hello Device::hello() {
    uint8_t v[] = {KBD_PROTO_MAJOR, KBD_PROTO_MINOR};
    auto h = parse_hello(call(KBD_REQ_HELLO, v));
    if (!h) throw std::runtime_error("malformed HELLO response");
    return *h;
}

Status Device::status() {
    auto s = parse_status(call(KBD_REQ_STATUS));
    if (!s) throw std::runtime_error("malformed STATUS response");
    return *s;
}

void Device::keyboard(const std::array<uint8_t, 8>& report) { retry_busy(KBD_REQ_KEYBOARD, report); }

void Device::consumer(uint16_t usage) {
    uint8_t p[] = {uint8_t(usage), uint8_t(usage >> 8)};
    retry_busy(KBD_REQ_CONSUMER, p);
}

void Device::retry_busy(uint8_t type, std::span<const uint8_t> payload) {
    auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        auto r = request(type, payload);
        if (r.status == KBD_ST_BUSY && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(10ms);
            continue;
        }
        r.ok();
        return;
    }
}

std::optional<Event> Device::next_event(ms wait) {
    std::unique_lock lk(mu_);
    cv_.wait_for(lk, wait, [&] { return !events_.empty() || closed_; });
    if (events_.empty()) {
        if (closed_) throw std::runtime_error("device connection closed");
        return std::nullopt;
    }
    Event e = std::move(events_.front());
    events_.pop_front();
    return e;
}
