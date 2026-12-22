// connection: bounded request-response state machine on per-socket strands
// SPEC: spec.md#client-wire-protocol-v1
#include <asio.hpp>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

#include "net/gateway.h"
#include "vesta/net/frame.h"

namespace vesta::net {
namespace {

using asio::ip::tcp;
using namespace std::chrono;

constexpr int kSendBufferBytes = 256 << 10;
}

struct Gateway::State : std::enable_shared_from_this<State> {
  struct Connection;

  State(Config settings, Dispatch handler, Clock& clock)
      : config(std::move(settings)),
        dispatch(std::move(handler)),
        clock(clock),
        acceptor(io, tcp::endpoint(asio::ip::make_address(config.listen_address), config.port)),
        workers(config.io_threads) {}

  void accept();
  bool reserve(size_t bytes) {
    std::lock_guard lock(budget);
    if (items >= config.wire.queue_max_items ||
        bytes > config.wire.queue_max_bytes - queued_bytes) {
      return false;
    }
    ++items;
    queued_bytes += bytes;
    return true;
  }

  void release(size_t bytes) {
    std::lock_guard lock(budget);
    --items;
    queued_bytes -= bytes;
  }

  Config config;
  Dispatch dispatch;
  Clock& clock;
  asio::io_context io;
  tcp::acceptor acceptor;
  asio::thread_pool workers;
  std::atomic<uint32_t> connections{0};
  std::mutex budget;
  uint64_t items = 0;
  uint64_t queued_bytes = 0;
};

struct Gateway::State::Connection : std::enable_shared_from_this<Connection> {
  Connection(State& state, tcp::socket client)
      : server(state), socket(std::move(client)), executor(socket.get_executor()), timer(executor) {
    ++server.connections;
  }

  void close() {
    if (!socket.is_open()) return;
    --server.connections;
    timer.cancel();
    asio::error_code ignored;
    socket.close(ignored);
  }

  void deadline(uint32_t ms) {
    const auto generation = ++timer_generation;
    timer.expires_after(milliseconds(ms));
    timer.async_wait([self = shared_from_this(), generation](asio::error_code ec) {
      if (!ec && generation == self->timer_generation) self->close();
    });
  }

  void read() {
    asio::async_read(socket, asio::buffer(header.data(), 1),
                     [self = shared_from_this()](asio::error_code ec, size_t) {
                       if (ec || !self->socket.is_open()) return self->close();
                       self->deadline(self->server.config.wire.partial_frame_timeout_ms);
                       asio::async_read(
                           self->socket,
                           asio::buffer(self->header.data() + 1, self->header.size() - 1),
                           [self](asio::error_code err, size_t) {
                             if (err || !self->socket.is_open()) return self->close();
                             self->read_body();
                           });
                     });
  }

  void read_body() {
    const auto [status, frame] = parse_frame(header, server.config.wire.max_frame_bytes, nullptr);
    request_id = frame.request_id;
    if (status == FrameStatus::kUnsupported) return fail(Code::kUnsupportedVersion, true);
    if (status == FrameStatus::kTooLarge) return fail(Code::kFrameTooLarge, true);
    if (status != FrameStatus::kNeedMore || frame.kind != kKindRequest) {
      return fail(Code::kBadFrame, true);
    }

    uint32_t size = 0;
    for (size_t i = 0; i < 4; ++i) size = (size << 8U) | std::to_integer<uint8_t>(header[i]);
    body.resize(size);
    asio::async_read(socket, asio::buffer(body),
                     [self = shared_from_this()](asio::error_code ec, size_t) {
                       if (ec || !self->socket.is_open()) return self->close();
                       ++self->timer_generation;
                       self->timer.cancel();
                       self->handle();
                     });
  }

  void handle() {
    if (tenant.empty()) {
      auto request = parse_strict(body, server.config.json);
      if (!request || parse_op(*request) != Op::kAuth || !authenticate(server.config, *request)) {
        return fail(Code::kUnauthenticated, true);
      }
      tenant = request->get("tenant_id")->as_string();
      return write(encode_auth(server.config), false);
    }

    const size_t bytes = body.size() + header.size();
    if (!server.reserve(bytes)) return fail(Code::kBusy, false);
    const auto queued_at = server.clock.steady_us();
    deadline(server.config.wire.request_timeout_ms);
    const auto owner = server.weak_from_this();
    auto ticket = std::shared_ptr<void>(nullptr, [owner, bytes](void*) {
      if (auto live = owner.lock()) live->release(bytes);
    });
    auto reply = [owner, client = weak_from_this(), ticket = std::move(ticket)](
                     std::string response, bool close_after = false) mutable {
      auto live = owner.lock();
      if (!live) return;
      if (auto conn = client.lock()) {
        asio::post(conn->executor, [client, ticket = std::move(ticket),
                                    response = std::move(response), close_after]() mutable {
          ticket.reset();
          if (auto conn = client.lock(); conn && conn->socket.is_open()) {
            conn->write(std::move(response), close_after);
          }
        });
      }
    };
    asio::post(server.workers, [state = &server, queued_at, raw = std::move(body), tenant = tenant,
                                reply = std::move(reply)]() mutable {
      const auto queue_expired = [state, queued_at] {
        return state->clock.steady_us() - queued_at >= 1000LL * state->config.wire.queue_timeout_ms;
      };
      if (queue_expired()) return reply(wire_error(make_status(Code::kBusy)));
      auto request = parse_strict(raw, state->config.json);
      if (!request) return reply(wire_error(request.error()));
      auto op = parse_op(*request);
      if (!op) return reply(wire_error(op.error()));
      if (*op == Op::kAuth) return reply(wire_error(make_status(Code::kUnauthenticated)), true);
      if (queue_expired()) return reply(wire_error(make_status(Code::kBusy)));
      state->dispatch(*op, *request, tenant, raw, std::move(reply));
    });
  }

  void fail(Code code, bool close_after) { write(wire_error(make_status(code)), close_after); }

  void write(std::string json, bool close_after) {
    std::string{}.swap(body);
    if (json.size() > server.config.wire.max_response_bytes) {
      json = wire_error(make_status(Code::kLimitExceeded));
    }
    if (json.size() > server.config.wire.max_response_bytes ||
        json.size() + header.size() > server.config.wire.outbound_bytes_cap) {
      return close();
    }
    outbound = encode_frame({kProtocolVersion, kKindResponse, request_id, std::move(json)});
    deadline(server.config.wire.request_timeout_ms);
    asio::async_write(socket, asio::buffer(outbound),
                      [self = shared_from_this(), close_after](asio::error_code ec, size_t) {
                        if (ec || close_after || !self->socket.is_open()) return self->close();
                        ++self->timer_generation;
                        self->timer.cancel();
                        std::vector<std::byte>{}.swap(self->outbound);
                        self->read();
                      });
  }

  State& server;
  tcp::socket socket;
  const asio::any_io_executor executor;
  asio::steady_timer timer;
  std::array<std::byte, kFrameHeaderLen> header{};
  uint64_t request_id = 0;
  uint64_t timer_generation = 0;
  std::string body;
  std::string tenant;
  std::vector<std::byte> outbound;
};

void Gateway::State::accept() {
  acceptor.async_accept(asio::make_strand(io), [this](asio::error_code ec, tcp::socket socket) {
    if (!ec && connections.load() < config.wire.max_connections) {
      asio::error_code ignored;
      socket.set_option(asio::socket_base::send_buffer_size(kSendBufferBytes), ignored);
      auto connection = std::make_shared<Connection>(*this, std::move(socket));
      asio::dispatch(connection->socket.get_executor(), [connection] { connection->read(); });
    }
    if (ec != asio::error::operation_aborted) accept();
  });
}

Gateway::Gateway(Config config, Dispatch dispatch, Clock& clock)
    : state_(std::make_shared<State>(std::move(config), std::move(dispatch), clock)) {
  state_->accept();
}

Gateway::~Gateway() {
  stop();
  state_->workers.stop();
  state_->workers.join();
}

void Gateway::run() {
  std::vector<std::jthread> threads;
  for (uint32_t i = 1; i < state_->config.io_threads; ++i) {
    threads.emplace_back([this] { state_->io.run(); });
  }
  state_->io.run();
}

void Gateway::stop() { state_->io.stop(); }

uint16_t Gateway::bound_port() const { return state_->acceptor.local_endpoint().port(); }

}
