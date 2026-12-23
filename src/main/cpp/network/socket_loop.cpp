#include "socket_loop.h"

#include <algorithm>
#include <cstring>
#include <poll.h>

namespace r744::socket_loop {
namespace {

std::int64_t now_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               Clock::now().time_since_epoch())
        .count();
}

}

bool valid_utf8(std::string_view text) {
    std::size_t i = 0;
    while (i < text.size()) {
        auto c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        std::uint32_t cp;
        std::uint32_t min_cp;
        std::size_t extra;
        if ((c & 0xe0) == 0xc0) {
            cp = c & 0x1f;
            min_cp = 0x80;
            extra = 1;
        } else if ((c & 0xf0) == 0xe0) {
            cp = c & 0x0f;
            min_cp = 0x800;
            extra = 2;
        } else if ((c & 0xf8) == 0xf0) {
            cp = c & 0x07;
            min_cp = 0x10000;
            extra = 3;
        } else {
            return false;
        }
        if (i + extra >= text.size()) return false;
        for (std::size_t j = 1; j <= extra; ++j) {
            auto cc = static_cast<unsigned char>(text[i + j]);
            if ((cc & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3f);
        }
        if (cp < min_cp || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return false;
        i += extra + 1;
    }
    return true;
}

bool valid_close_code(std::uint16_t code) {
    return (code >= 1000 && code <= 1003) ||
           (code >= 1007 && code <= 1014) || (code >= 3000 && code <= 4999);
}

void WebSocket::queue_locked(SocketEvent&& event) {
    event.timestamp_us = now_us();
    queued_event_bytes_ += event.payload.size();
    events_.push_back(std::move(event));
}

void WebSocket::finish_locked(std::uint16_t code, std::string_view reason) {
    if (state_ == State::Finished) return;
    state_ = State::Finished;
    outbound_.clear();
    queued_send_bytes_ = 0;
    SocketEvent event;
    event.type = SocketEvent::Type::Close;
    event.code = code;
    event.reason = std::string(reason.substr(0, 1024));
    queue_locked(std::move(event));
}

bool WebSocket::take(SocketEvent& event) {
    bool wake_loop = false;
    {
        std::lock_guard lock(mutex_);
        if (events_.empty()) return false;
        event = std::move(events_.front());
        events_.pop_front();
        queued_event_bytes_ -= std::min(queued_event_bytes_, event.payload.size());
        if (backpressured_ && events_.size() < kMaxQueuedEvents &&
            queued_event_bytes_ <= kBackpressureBytes) {
            backpressured_ = false;
            wake_loop = true;
        }
    }
    std::function<void()> wake_fn;
    if (wake_loop) {
        std::lock_guard lock(mutex_);
        wake_fn = wake;
    }
    if (wake_fn) {
        try {
            wake_fn();
        } catch (...) {
        }
    }
    return true;
}

bool WebSocket::connected() const {
    std::lock_guard lock(mutex_);
    return state_ == State::Open;
}

bool WebSocket::send(std::string payload, bool binary, std::string& error) {
    if (payload.size() > kMaxMessageBytes) {
        error = "WebSocket message limit";
        return false;
    }
    if (!binary && !valid_utf8(payload)) {
        error = "WebSocket text must be UTF-8";
        return false;
    }
    {
        std::lock_guard lock(mutex_);
        if (state_ != State::Open) {
            error = "WebSocket is closed";
            return false;
        }
        if (queued_send_bytes_ > kMaxSendQueuedBytes ||
            payload.size() > kMaxSendQueuedBytes - queued_send_bytes_ ||
            outbound_.size() >= kMaxSendQueuedEvents) {
            error = "WebSocket send queue limit";
            return false;
        }
        queued_send_bytes_ += payload.size();
        outbound_.push_back(Outbound{std::move(payload), binary ? kWsBinary : kWsText});
    }
    std::function<void()> wake_fn;
    {
        std::lock_guard lock(mutex_);
        wake_fn = wake;
    }
    if (wake_fn) {
        try {
            wake_fn();
        } catch (...) {
        }
    }
    return true;
}

void WebSocket::request_close(std::uint16_t code, std::string reason) {
    if (!valid_close_code(code)) code = 1000;
    if (reason.size() > 123) reason.resize(123);
    while (!reason.empty() && !valid_utf8(reason)) reason.pop_back();
    std::function<void()> wake_fn;
    {
        std::lock_guard lock(mutex_);
        if (state_ != State::Open) return;
        state_ = State::CloseRequested;
        close_code_ = code;
        close_reason_ = std::move(reason);
        wake_fn = wake;
    }
    if (wake_fn) {
        try {
            wake_fn();
        } catch (...) {
        }
    }
}

void WebSocket::abort_connect() {
    std::function<void()> wake_fn;
    {
        std::lock_guard lock(mutex_);
        receiver_ = nullptr;
        transport_abandoned_ = true;
        state_ = State::Finished;
        wake_fn = wake;
    }
    if (wake_fn) {
        try {
            wake_fn();
        } catch (...) {
        }
    }
}

SocketLoop::SocketLoop(WaitFn wait, WakeFn wake, HandshakeFactory handshake_factory)
    : wait_(std::move(wait)),
      wake_(std::move(wake)),
      handshake_factory_(std::move(handshake_factory)) {}

SocketLoop::~SocketLoop() {
    stop();
}

void SocketLoop::stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    if (wake_) {
        try {
            wake_();
        } catch (...) {
        }
    }
    if (thread_.joinable()) {
        if (thread_.get_id() == std::this_thread::get_id())
            thread_.detach();
        else
            thread_.join();
    }
    std::array<std::shared_ptr<WebSocket>, kMaxSockets> slots;
    {
        std::lock_guard lock(mutex_);
        slots = slots_;
    }
    for (auto& socket : slots) {
        if (!socket) continue;
        std::lock_guard lock(socket->mutex());
        socket->finish_locked(1006, "WebSocket event loop stopped");
    }
}

bool SocketLoop::open(std::shared_ptr<WebSocket> socket, ConnectReceiver receiver,
                      std::string& error) {
    if (!socket || !receiver) {
        error = "WebSocket connection has no receiver";
        return false;
    }
    {
        std::lock_guard lock(mutex_);
        if (stopping_) {
            error = "WebSocket event loop stopped";
            return false;
        }
        auto slot = std::find(slots_.begin(), slots_.end(), nullptr);
        if (slot == slots_.end()) {
            error = "WebSocket handle limit";
            return false;
        }
        {
            std::lock_guard socket_lock(socket->mutex());
            Request& request = socket->request_;
            if (request.url.empty() || request.url.size() > 8192 ||
                request.ca_info.size() > 4096 ||
                request.headers.size() > 128) {
                error = "WebSocket request is invalid";
                return false;
            }
            std::size_t header_bytes = 0;
            for (const auto& [name, value] : request.headers) {
                header_bytes += name.size() + value.size() + 4;
                if (name.empty() || name.size() > 256 ||
                    value.size() > 8192 || header_bytes > 65536) {
                    error = "WebSocket request is invalid";
                    return false;
                }
            }
            request.handshake_timeout_ms =
                std::clamp<std::uint32_t>(request.handshake_timeout_ms, 1,
                                          60000);
            request.ping_interval_ms =
                std::min<std::uint32_t>(request.ping_interval_ms, 3600000);
            request.ping_timeout_ms =
                std::min<std::uint32_t>(request.ping_timeout_ms, 3600000);
            socket->receiver_ = std::move(receiver);
            socket->wake = wake_;
        }
        *slot = socket;
        if (!started_) {
            if (thread_.joinable()) {
                if (thread_.get_id() == std::this_thread::get_id()) {
                    slot->reset();
                    error = "WebSocket event loop stopped";
                    return false;
                }
                thread_.join();
            }
            try {
                thread_ = std::thread([this] { run(); });
                started_ = true;
            } catch (...) {
                slot->reset();
                error = "WebSocket event loop unavailable";
                return false;
            }
        }
    }
    if (wake_) {
        try {
            wake_();
        } catch (...) {
        }
    }
    return true;
}

void SocketLoop::abort(const void* receiver_id) {
    std::array<std::shared_ptr<WebSocket>, kMaxSockets> slots;
    {
        std::lock_guard lock(mutex_);
        slots = slots_;
    }
    bool woke = false;
    for (auto& socket : slots) {
        if (!socket) continue;
        std::lock_guard lock(socket->mutex());
        if (socket->receiver_ &&
            socket->receiver_.target<void>() == receiver_id) {
            socket->receiver_ = nullptr;
            socket->transport_abandoned_ = true;
            socket->state_ = State::Finished;
            woke = true;
        }
    }
    if (woke && wake_) {
        try {
            wake_();
        } catch (...) {
        }
    }
}

void SocketLoop::remove_from_slots(const WebSocket* socket) {
    std::lock_guard lock(mutex_);
    for (auto& slot : slots_) {
        if (slot.get() == socket) slot.reset();
    }
}

void SocketLoop::run() {
    for (;;) {
        std::array<std::shared_ptr<WebSocket>, kMaxSockets> slots;
        {
            std::lock_guard lock(mutex_);
            if (stopping_) return;
            slots = slots_;
        }
        PollSet poll_set;
        poll_set.reset();
        TimePoint now = Clock::now();
        bool progress = false;
        for (auto& socket : slots) {
            if (!socket) continue;
            try {
                Turn turn = this->turn(socket, now, poll_set);
                progress = report(*socket, turn, poll_set) || progress;
            } catch (...) {
                std::lock_guard lock(socket->mutex());
                socket->finish_locked(1006, "WebSocket event loop failed");
            }
        }
        int timeout_ms;
        if (progress) {
            timeout_ms = 0;
        } else if (poll_set.deadline == TimePoint::max()) {
            timeout_ms = 0x7fffffff;
        } else {
            auto remaining = poll_set.deadline - Clock::now();
            if (remaining <= std::chrono::nanoseconds(0)) {
                timeout_ms = 0;
            } else {
                auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              remaining + std::chrono::milliseconds(1) -
                              std::chrono::nanoseconds(1))
                              .count();
                timeout_ms = static_cast<int>(std::min<std::int64_t>(ms, 0x7fffffff));
            }
        }
        if (wait_broken_.exchange(false)) {
            poll_failures_.fetch_add(1);
            fail_all();
            return;
        }
        int result = 0;
        try {
            result = wait_ ? wait_(timeout_ms, poll_set) : 0;
        } catch (...) {
            result = -1;
        }
        if (result != 0) {
            poll_failures_.fetch_add(1);
            fail_all();
            return;
        }
    }
}

Turn SocketLoop::turn(const std::shared_ptr<WebSocket>& socket, TimePoint now,
                      PollSet& poll_set) {
    WebSocket& ws = *socket;
    State state;
    bool abandoned;
    {
        std::lock_guard lock(ws.mutex());
        state = ws.state_;
        abandoned = ws.transport_abandoned_;
        if (state == State::CloseRequested &&
            ws.reported_state_ != State::CloseRequested) {
            ws.deadline_ = now + kCloseGrace;
            ws.deadline_cap_ = now + kCloseDrainCap;
            ws.reported_state_ = State::CloseRequested;
        } else if (state != State::CloseRequested) {
            ws.reported_state_ = state;
        }
    }
    switch (state) {
        case State::Connecting:
            return turn_connecting(ws, now, poll_set);
        case State::Open: {
            bool peer_dead = false;
            {
            std::lock_guard lock(ws.mutex());
            if (!ws.ping_outstanding_) {
                if (ws.request_.ping_interval_ms != 0 &&
                    now - ws.last_activity_ >=
                        std::chrono::milliseconds(ws.request_.ping_interval_ms)) {
                    ws.ping_due_ = true;
                }
            } else if (ws.request_.ping_timeout_ms != 0 &&
                       now - ws.ping_sent_at_ >=
                           std::chrono::milliseconds(ws.request_.ping_timeout_ms)) {
                ws.finish_locked(1006, "WebSocket peer stopped responding");
                peer_dead = true;
            }
            }
            if (peer_dead) return Turn{Turn::Kind::Finished, false, false};
            return turn_open(ws, now);
        }
        case State::CloseRequested:
        case State::CloseSent:
            if (now < ws.deadline_) return turn_open(ws, now);
            {
                std::lock_guard lock(ws.mutex());
                ws.finish_locked(1006, "WebSocket close timeout");
            }
            return Turn{Turn::Kind::Finished, false, false};
        case State::PeerClose:
            if (now < ws.deadline_) return turn_open(ws, now);
            {
                std::lock_guard lock(ws.mutex());
                ws.finish_locked(ws.close_code_, ws.close_reason_);
            }
            return Turn{Turn::Kind::Finished, false, false};
        case State::Finished:
            if (ws.transport_) ws.transport_->release();
            if (abandoned) remove_from_slots(&ws);
            return Turn{Turn::Kind::Finished, false, false};
    }
    return Turn{};
}

Turn SocketLoop::turn_connecting(WebSocket& ws, TimePoint now, PollSet& poll_set) {
    std::string error;
    AdvanceResult result;
    if (!ws.handshake_) {
        ws.handshake_ = handshake_factory_ ? handshake_factory_(ws.request_) : nullptr;
        if (!ws.handshake_) error = "WebSocket handshake unavailable";
        if (error.empty() && !ws.handshake_->start_hop(now, error)) {
            result = AdvanceResult::Failed;
        } else if (error.empty()) {
            result = ws.handshake_->advance(now, error);
        } else {
            result = AdvanceResult::Failed;
        }
    } else {
        result = ws.handshake_->advance(now, error);
    }
    if (result == AdvanceResult::Pending) {
        ws.handshake_->poll(now, poll_set);
        return Turn{Turn::Kind::HandshakePending, false, false};
    }
    ConnectReceiver receiver;
    bool connected = false;
    if (result == AdvanceResult::Connected) {
        ws.transport_ = ws.handshake_->take_transport();
        if (!ws.transport_ || !ws.transport_->clear_handshake_options()) {
            error = "WebSocket handshake cleanup failed";
            result = AdvanceResult::Failed;
        } else {
            ws.handshake_->clear_header_list();
            ws.handshake_->drop_hop();
            ws.handshake_.reset();
            ws.request_.url.clear();
            ws.last_activity_ = now;
            std::lock_guard lock(ws.mutex());
            if (ws.state_ == State::Connecting) {
                ws.state_ = State::Open;
                ws.reported_state_ = State::Open;
                connected = true;
            }
            receiver = std::move(ws.receiver_);
            ws.receiver_ = nullptr;
        }
    }
    if (result == AdvanceResult::Failed) {
        {
            std::lock_guard lock(ws.mutex());
            ws.transport_abandoned_ = true;
            ws.state_ = State::Finished;
            receiver = std::move(ws.receiver_);
            ws.receiver_ = nullptr;
        }
        if (ws.transport_) ws.transport_->release();
        remove_from_slots(&ws);
        if (receiver) {
            try {
                receiver(nullptr, error);
            } catch (...) {
            }
        }
        return Turn{Turn::Kind::ConnectFailed, false, false};
    }
    if (receiver) {
        try {
            receiver(connected ? ws.shared_from_this() : nullptr,
                     connected ? std::string() : error);
        } catch (...) {
        }
    }
    return Turn{Turn::Kind::Connected, false, false};
}

Turn SocketLoop::turn_open(WebSocket& ws, TimePoint now) {
    Turn turn;
    if (!ws.transport_) {
        std::lock_guard lock(ws.mutex());
        ws.finish_locked(1006, "WebSocket socket unavailable");
        return Turn{Turn::Kind::Finished, false, false};
    }
    for (int batch = 0; batch < kSendBatch; ++batch) {
        if (!ws.send_active_) {
            std::lock_guard lock(ws.mutex());
            State state = ws.state_;
            bool can_send = state == State::Open ||
                            (state == State::CloseRequested && !ws.close_queued_);
            bool pong = ws.pong_pending_ && can_send;
            ws.pong_pending_ = pong;
            ws.ping_due_ = ws.ping_due_ && state == State::Open;
            if (pong) {
                ws.pong_pending_ = false;
                ws.send_buffer_ = std::move(ws.pong_payload_);
                ws.pong_payload_.clear();
                ws.send_flags_ = kWsPong;
                ws.send_counted_ = false;
            } else if (ws.ping_due_) {
                ws.ping_due_ = false;
                ws.send_buffer_.clear();
                ws.send_flags_ = kWsPing;
                ws.send_counted_ = false;
            } else if (can_send && !ws.outbound_.empty()) {
                ws.send_buffer_ = std::move(ws.outbound_.front().payload);
                ws.send_flags_ = ws.outbound_.front().flags;
                ws.outbound_.pop_front();
                ws.send_counted_ = true;
            } else if ((state == State::CloseRequested || state == State::PeerClose) &&
                       !ws.close_queued_) {
                ws.close_queued_ = true;
                ws.send_buffer_.clear();
                if (!(state == State::PeerClose && ws.close_code_ == 1005)) {
                    std::uint16_t code = valid_close_code(ws.close_code_)
                                             ? ws.close_code_
                                             : 1000;
                    ws.send_buffer_.push_back(static_cast<char>(code >> 8));
                    ws.send_buffer_.push_back(static_cast<char>(code & 0xff));
                    std::string_view reason(ws.close_reason_);
                    if (reason.size() > 123) reason = reason.substr(0, 123);
                    ws.send_buffer_.append(reason);
                }
                ws.send_flags_ = kWsClose;
                ws.send_counted_ = false;
            } else {
                turn.read_blocked = true;
                break;
            }
            ws.send_offset_ = 0;
            ws.send_active_ = true;
        }
        if (ws.send_offset_ > ws.send_buffer_.size()) {
            std::lock_guard lock(ws.mutex());
            ws.finish_locked(1006, "WebSocket send failed");
            return Turn{Turn::Kind::Finished, false, false};
        }
        std::size_t remaining = ws.send_buffer_.size() - ws.send_offset_;
        std::size_t sent = 0;
        int code = ws.transport_->ws_send(
            ws.send_buffer_.data() + ws.send_offset_, remaining, sent,
            ws.send_flags_);
        if (sent > remaining) {
            std::lock_guard lock(ws.mutex());
            ws.finish_locked(1006, "WebSocket send failed");
            return Turn{Turn::Kind::Finished, false, false};
        }
        ws.send_offset_ += sent;
        if (sent > 0 && ws.reported_state_ == State::CloseRequested) {
            ws.deadline_ = std::min(ws.deadline_cap_, now + kCloseGrace);
        }
        if (code == kCurlAgain) {
            turn.want_write = true;
            turn.read_blocked = false;
            break;
        }
        if (code != kCurlOk) {
            std::string error = ws.transport_->strerror(code);
            std::lock_guard lock(ws.mutex());
            if (ws.state_ == State::PeerClose) {
                ws.finish_locked(ws.close_code_, ws.close_reason_);
            } else {
                ws.finish_locked(1006, error);
            }
            return Turn{Turn::Kind::Finished, false, false};
        }
        if (ws.send_offset_ < ws.send_buffer_.size()) continue;
        std::uint32_t flags = ws.send_flags_;
        bool counted = ws.send_counted_;
        std::size_t size = ws.send_buffer_.size();
        ws.send_buffer_.clear();
        ws.send_flags_ = 0;
        ws.send_offset_ = 0;
        ws.send_active_ = false;
        ws.send_counted_ = false;
        if (flags & kWsPing) {
            ws.ping_outstanding_ = true;
            ws.ping_sent_at_ = now;
            continue;
        }
        if (flags & kWsPong) continue;
        std::lock_guard lock(ws.mutex());
        if (counted) {
            ws.queued_send_bytes_ -= std::min(ws.queued_send_bytes_, size);
        }
        if (flags & kWsClose) {
            if (ws.state_ == State::PeerClose) {
                ws.finish_locked(ws.close_code_, ws.close_reason_);
            } else if (ws.state_ == State::CloseRequested) {
                ws.state_ = State::CloseSent;
                ws.reported_state_ = State::CloseSent;
                ws.deadline_ = now + kCloseGrace;
                ws.deadline_cap_ = now + kCloseWaitCap;
                continue;
            }
        }
        if (ws.state_ == State::Finished) {
            return Turn{Turn::Kind::Finished, false, false};
        }
    }
    if (turn.want_write && ws.send_active_) {
    } else {
        turn.read_blocked = true;
    }

    std::array<char, kRecvBufferBytes> buffer;
    for (int batch = 0; batch < kRecvBatch; ++batch) {
        {
            std::lock_guard lock(ws.mutex());
            if (ws.state_ == State::Finished) {
                return Turn{Turn::Kind::Finished, false, false};
            }
            ws.backpressured_ = ws.events_.size() > kBackpressureEvents ||
                                ws.queued_event_bytes_ > kBackpressureBytes;
            if (ws.backpressured_) {
                ws.ping_outstanding_ = false;
                ws.last_activity_ = now;
                return Turn{Turn::Kind::Backpressure, false, false};
            }
        }
        std::size_t received = 0;
        const FrameMeta* meta = nullptr;
        int code = ws.transport_->ws_recv(buffer.data(), buffer.size(), received, meta);
        if (received > buffer.size()) {
            std::lock_guard lock(ws.mutex());
            ws.finish_locked(1002, "invalid WebSocket frame");
            return Turn{Turn::Kind::Finished, false, false};
        }
        if (code == kCurlAgain) {
            turn.kind = Turn::Kind::HandshakePending;
            return turn;
        }
        if (code != kCurlOk) {
            std::string error = code == kCurlClosedByPeer
                                    ? "WebSocket connection closed by the server "
                                      "without a close frame"
                                    : ws.transport_->strerror(code);
            std::lock_guard lock(ws.mutex());
            if (ws.state_ == State::PeerClose) {
                ws.finish_locked(ws.close_code_, ws.close_reason_);
            } else {
                ws.finish_locked(1006, error);
            }
            return Turn{Turn::Kind::Finished, false, false};
        }
        ws.ping_outstanding_ = false;
        ws.last_activity_ = now;
        if (ws.reported_state_ == State::CloseSent) {
            ws.deadline_ = std::min(ws.deadline_cap_, now + kCloseGrace);
        }
        auto finish = [&](std::uint16_t close_code, std::string_view reason) {
            std::lock_guard lock(ws.mutex());
            ws.finish_locked(close_code, reason);
            return Turn{Turn::Kind::Finished, false, false};
        };
        if (meta == nullptr) {
            return finish(1002, "WebSocket frame metadata missing");
        }
        std::string_view chunk(buffer.data(), received);
        bool complete = meta->bytes_left == 0 && !(meta->flags & kWsCont);
        if (meta->flags & kWsControlMask) {
            if (received > kMaxControlBytes - ws.control_.size()) {
                return finish(1002, "invalid WebSocket control frame");
            }
            ws.control_.append(chunk);
            if (!complete) continue;
            std::string payload = std::move(ws.control_);
            ws.control_.clear();
            if (meta->flags & kWsPing) {
                std::lock_guard lock(ws.mutex());
                ws.pong_payload_ = std::move(payload);
                ws.pong_pending_ = true;
                continue;
            }
            if (meta->flags & kWsPong) continue;
            std::uint16_t close_code = 1005;
            std::string reason;
            if (payload.size() == 1) {
                return finish(1002, "invalid WebSocket close frame");
            }
            if (payload.size() >= 2) {
                close_code = static_cast<std::uint16_t>(
                    (static_cast<unsigned char>(payload[0]) << 8) |
                    static_cast<unsigned char>(payload[1]));
                reason = payload.substr(2);
                if (!valid_close_code(close_code) || !valid_utf8(reason)) {
                    return finish(1002, "invalid WebSocket close payload");
                }
            }
            std::lock_guard lock(ws.mutex());
            if (ws.state_ == State::Open || ws.state_ == State::CloseRequested) {
                ws.close_code_ = close_code;
                ws.close_reason_ = reason;
                ws.state_ = State::PeerClose;
                ws.reported_state_ = State::PeerClose;
                ws.deadline_ = now + kCloseGrace;
                ws.outbound_.clear();
                ws.queued_send_bytes_ =
                    (ws.send_active_ && ws.send_counted_) ? ws.send_buffer_.size() : 0;
                ws.pong_pending_ = false;
                ws.ping_due_ = false;
                return Turn{Turn::Kind::ConnectFailed, false, false};
            }
            if (ws.state_ == State::CloseSent) {
                ws.finish_locked(close_code, reason);
                return Turn{Turn::Kind::Finished, false, false};
            }
            if (ws.state_ == State::Finished) {
                return Turn{Turn::Kind::Finished, false, false};
            }
            return Turn{Turn::Kind::ConnectFailed, false, false};
        }
        if ((meta->flags & (kWsText | kWsBinary)) == 0) {
            return finish(1002, "invalid WebSocket data frame");
        }
        if (ws.message_.size() > kMaxMessageBytes ||
            received > kMaxMessageBytes - ws.message_.size()) {
            return finish(1009, "WebSocket message limit");
        }
        if (ws.message_.empty()) {
            ws.message_binary_ = (meta->flags & kWsBinary) != 0;
            std::size_t reserve = received;
            if (meta->bytes_left > 0) {
                reserve += static_cast<std::size_t>(std::min<std::int64_t>(
                    meta->bytes_left,
                    static_cast<std::int64_t>(kMaxMessageBytes)));
            }
            ws.message_.reserve(std::min(reserve, kMaxMessageBytes));
        }
        ws.message_.append(chunk);
        if (!complete) continue;
        if (!ws.message_binary_ && !valid_utf8(ws.message_)) {
            return finish(1007, "WebSocket text must be UTF-8");
        }
        std::lock_guard lock(ws.mutex());
        if (ws.state_ == State::Finished) {
            return Turn{Turn::Kind::Finished, false, false};
        }
        if (ws.events_.size() >= kMaxQueuedEvents ||
            ws.queued_event_bytes_ > kMaxQueuedBytes ||
            ws.message_.size() > kMaxQueuedBytes - ws.queued_event_bytes_) {
            ws.finish_locked(1009, "WebSocket receive queue limit");
            return Turn{Turn::Kind::Finished, false, false};
        }
        SocketEvent event;
        event.type = SocketEvent::Type::Message;
        event.payload = std::move(ws.message_);
        event.binary = ws.message_binary_;
        ws.message_.clear();
        ws.queue_locked(std::move(event));
    }
    turn.read_blocked = true;
    turn.want_write = false;
    return turn;
}

bool SocketLoop::report(WebSocket& ws, const Turn& turn, PollSet& poll_set) {
    if (turn.kind == Turn::Kind::Finished) {
        if (ws.transport_) ws.transport_->release();
        return false;
    }
    if (turn.kind != Turn::Kind::HandshakePending || ws.transport_) {
        int fd = -1;
        if (ws.transport_ && ws.transport_->active_socket(fd) && fd >= 0) {
            short events = 0;
            if (turn.kind != Turn::Kind::Backpressure) events |= POLLIN;
            if (turn.want_write) events |= POLLOUT;
            poll_set.add(fd, events);
        } else if (turn.kind != Turn::Kind::HandshakePending) {
            std::lock_guard lock(ws.mutex());
            ws.finish_locked(1006, "WebSocket socket unavailable");
            if (ws.transport_) ws.transport_->release();
            return false;
        }
    }
    {
        std::lock_guard lock(ws.mutex());
        if (ws.state_ == State::Open) {
            TimePoint when = ws.ping_outstanding_
                                 ? ws.ping_sent_at_ +
                                       std::chrono::milliseconds(
                                           ws.request_.ping_timeout_ms)
                                 : ws.last_activity_ +
                                       std::chrono::milliseconds(
                                           ws.request_.ping_interval_ms);
            if (ws.request_.ping_interval_ms != 0 ||
                ws.request_.ping_timeout_ms != 0) {
                poll_set.wake_at(when);
            }
        } else if (ws.state_ != State::Connecting) {
            poll_set.wake_at(ws.deadline_);
        }
    }
    int blocked = (turn.read_blocked ? 1 : 0) +
                  (turn.kind != Turn::Kind::ConnectFailed ? 1 : 0);
    if (blocked & 1) return true;
    if (turn.want_write) return false;
    std::lock_guard lock(ws.mutex());
    return ws.pong_pending_ || ws.ping_due_;
}

void SocketLoop::fail_all() {
    std::array<std::shared_ptr<WebSocket>, kMaxSockets> slots;
    {
        std::lock_guard lock(mutex_);
        slots = slots_;
        slots_.fill(nullptr);
        started_ = false;
    }
    for (auto& socket : slots) {
        if (!socket) continue;
        ConnectReceiver receiver;
        {
            std::lock_guard lock(socket->mutex());
            if (socket->receiver_) {
                socket->transport_abandoned_ = true;
                socket->state_ = State::Finished;
                receiver = std::move(socket->receiver_);
                socket->receiver_ = nullptr;
            } else {
                socket->finish_locked(1006, "WebSocket event loop failed");
            }
        }
        if (socket->transport_) socket->transport_->release();
        if (receiver) {
            try {
                receiver(nullptr, "WebSocket event loop failed");
            } catch (...) {
            }
        }
    }
}

}
