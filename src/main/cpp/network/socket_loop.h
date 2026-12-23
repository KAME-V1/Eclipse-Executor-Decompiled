#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace r744::socket_loop {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

inline constexpr std::size_t kMaxSockets = 8;
inline constexpr std::size_t kMaxPollEntries = 32;
inline constexpr int kSendBatch = 16;
inline constexpr int kRecvBatch = 32;
inline constexpr std::size_t kRecvBufferBytes = 0x4000;
inline constexpr std::size_t kMaxMessageBytes = 0x100000;
inline constexpr std::size_t kMaxControlBytes = 125;
inline constexpr std::size_t kBackpressureEvents = 62;
inline constexpr std::size_t kBackpressureBytes = 0x300000;
inline constexpr std::size_t kMaxQueuedEvents = 63;
inline constexpr std::size_t kMaxQueuedBytes = 0x400000;
inline constexpr std::size_t kMaxSendQueuedBytes = 0x400000;
inline constexpr std::size_t kMaxSendQueuedEvents = 0x1000;
inline constexpr auto kCloseGrace = std::chrono::seconds(5);
inline constexpr auto kCloseDrainCap = std::chrono::seconds(60);
inline constexpr auto kCloseWaitCap = std::chrono::seconds(30);

inline constexpr int kCurlOk = 0;
inline constexpr int kCurlAgain = 81;
inline constexpr int kCurlRecvError = 56;
inline constexpr int kCurlClosedByPeer = 52;

inline constexpr std::uint32_t kWsText = 1u << 0;
inline constexpr std::uint32_t kWsBinary = 1u << 1;
inline constexpr std::uint32_t kWsCont = 1u << 2;
inline constexpr std::uint32_t kWsClose = 1u << 3;
inline constexpr std::uint32_t kWsPing = 1u << 4;
inline constexpr std::uint32_t kWsPong = 1u << 6;
inline constexpr std::uint32_t kWsControlMask = kWsClose | kWsPing | kWsPong;

enum class State : std::uint8_t {
    Connecting = 0,
    Open = 1,
    CloseRequested = 2,
    CloseSent = 3,
    PeerClose = 4,
    Finished = 5,
};

struct SocketEvent {
    enum class Type : std::uint8_t { Message = 0, Close = 1 };
    Type type = Type::Message;
    std::string payload;
    std::string reason;
    bool binary = false;
    std::uint16_t code = 0;
    std::int64_t timestamp_us = 0;
};

struct PollEntry {
    int fd = -1;
    short events = 0;
    short revents = 0;
};

struct PollSet {
    std::array<PollEntry, kMaxPollEntries> entries{};
    std::size_t count = 0;
    TimePoint deadline = TimePoint::max();

    void reset() {
        count = 0;
        deadline = TimePoint::max();
    }
    void add(int fd, short events) {
        if (events == 0 || count > kMaxPollEntries - 1) return;
        entries[count++] = PollEntry{fd, events, 0};
    }
    void wake_at(TimePoint when) {
        if (when < deadline) deadline = when;
    }
};

struct Turn {
    enum class Kind : int {
        HandshakePending = 0,
        Connected = 1,
        ConnectFailed = 2,
        Backpressure = 3,
        Finished = 4,
    };
    Kind kind = Kind::HandshakePending;
    bool read_blocked = false;
    bool want_write = false;
};

struct FrameMeta {
    std::uint32_t flags = 0;
    std::int64_t bytes_left = 0;
};

class Transport {
public:
    virtual ~Transport() = default;
    virtual int ws_send(const char* data, std::size_t size, std::size_t& sent,
                        std::uint32_t flags) = 0;
    virtual int ws_recv(char* buffer, std::size_t capacity, std::size_t& received,
                        const FrameMeta*& meta) = 0;
    virtual bool active_socket(int& fd) = 0;
    virtual bool clear_handshake_options() = 0;
    virtual std::string strerror(int code) = 0;
    virtual void release() = 0;
};

enum class AdvanceResult : std::uint8_t { Pending = 0, Connected = 1, Failed = 2 };

class Handshake {
public:
    virtual ~Handshake() = default;
    virtual bool start_hop(TimePoint now, std::string& error) = 0;
    virtual AdvanceResult advance(TimePoint now, std::string& error) = 0;
    virtual void poll(TimePoint now, PollSet& poll_set) const = 0;
    virtual void drop_hop() = 0;
    virtual std::unique_ptr<Transport> take_transport() = 0;
    virtual void clear_header_list() = 0;
};

struct Request {
    std::string url;
    std::string ca_info;
    std::vector<std::pair<std::string, std::string>> headers;
    std::uint32_t handshake_timeout_ms = 20000;
    std::uint32_t ping_interval_ms = 0;
    std::uint32_t ping_timeout_ms = 0;
};

class WebSocket;
using ConnectReceiver =
    std::function<void(std::shared_ptr<WebSocket> socket, std::string error)>;

struct Outbound {
    std::string payload;
    std::uint32_t flags = 0;
};

class WebSocket : public std::enable_shared_from_this<WebSocket> {
public:
    explicit WebSocket(Request request) : request_(std::move(request)) {}

    std::mutex& mutex() { return mutex_; }
    State state_locked() const { return state_; }

    void finish_locked(std::uint16_t code, std::string_view reason);
    void queue_locked(SocketEvent&& event);
    bool take(SocketEvent& event);
    bool connected() const;

    bool send(std::string payload, bool binary, std::string& error);
    void request_close(std::uint16_t code, std::string reason);
    void abort_connect();

    std::function<void()> wake;

private:
    friend class SocketLoop;

    mutable std::mutex mutex_;
    State state_ = State::Connecting;
    State reported_state_ = State::Connecting;
    bool transport_abandoned_ = false;
    bool backpressured_ = false;

    ConnectReceiver receiver_;
    Request request_;
    std::unique_ptr<Handshake> handshake_;
    std::unique_ptr<Transport> transport_;

    std::deque<Outbound> outbound_;
    std::size_t queued_send_bytes_ = 0;
    std::deque<SocketEvent> events_;
    std::size_t queued_event_bytes_ = 0;

    std::string send_buffer_;
    std::uint32_t send_flags_ = 0;
    std::size_t send_offset_ = 0;
    bool send_active_ = false;
    bool send_counted_ = false;

    std::string message_;
    bool message_binary_ = false;
    std::string control_;
    std::string pong_payload_;
    bool pong_pending_ = false;
    bool ping_due_ = false;
    bool ping_outstanding_ = false;
    bool close_queued_ = false;
    std::uint16_t close_code_ = 1005;
    std::string close_reason_;

    TimePoint last_activity_{};
    TimePoint ping_sent_at_{};
    TimePoint deadline_{};
    TimePoint deadline_cap_{};
};

class SocketLoop {
public:
    using WaitFn = std::function<int(int timeout_ms, PollSet& poll_set)>;
    using WakeFn = std::function<void()>;
    using HandshakeFactory =
        std::function<std::unique_ptr<Handshake>(const Request& request)>;

    SocketLoop(WaitFn wait, WakeFn wake, HandshakeFactory handshake_factory);
    ~SocketLoop();

    SocketLoop(const SocketLoop&) = delete;
    SocketLoop& operator=(const SocketLoop&) = delete;

    bool open(std::shared_ptr<WebSocket> socket, ConnectReceiver receiver,
              std::string& error);
    void abort(const void* receiver_id);
    void stop();

    std::uint64_t poll_failures() const { return poll_failures_.load(); }
    std::uint64_t wake_failures() const { return wake_failures_.load(); }

private:
    void run();
    Turn turn(const std::shared_ptr<WebSocket>& socket, TimePoint now,
              PollSet& poll_set);
    Turn turn_connecting(WebSocket& socket, TimePoint now, PollSet& poll_set);
    Turn turn_open(WebSocket& socket, TimePoint now);
    bool report(WebSocket& socket, const Turn& turn, PollSet& poll_set);
    void fail_all();
    void remove_from_slots(const WebSocket* socket);
    void wake_locked_or_not();

    std::mutex mutex_;
    std::array<std::shared_ptr<WebSocket>, kMaxSockets> slots_{};
    std::thread thread_;
    bool stopping_ = false;
    bool started_ = false;
    std::atomic<bool> wait_broken_{false};
    std::atomic<std::uint64_t> poll_failures_{0};
    std::atomic<std::uint64_t> wake_failures_{0};

    WaitFn wait_;
    WakeFn wake_;
    HandshakeFactory handshake_factory_;
};

bool valid_utf8(std::string_view text);
bool valid_close_code(std::uint16_t code);

}
