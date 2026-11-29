#include "sse_client.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <utility>
#include <variant>

#include <boost/asio/error.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <boost/asio/strand.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/version.hpp>

#include <openssl/err.h>
#include <openssl/ssl.h>

#include "sse_parser.hpp"

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
namespace ssl = boost::asio::ssl;
using tcp = boost::asio::ip::tcp;

class SseClient::Impl : public std::enable_shared_from_this<SseClient::Impl>
{
  using TcpStream = beast::tcp_stream;
  using SslStream = beast::ssl_stream<beast::tcp_stream>;
  using StreamVariant = std::variant<TcpStream, SslStream>;

  static constexpr std::chrono::seconds connectTimeout{30};

  net::strand<net::io_context::executor_type> strand_;
  tcp::resolver resolver_;
  StreamVariant stream_;
  beast::flat_buffer buffer_;
  http::request<http::empty_body> req_;
  std::string host_;

  http::response_parser<http::buffer_body> parser_;
  std::array<char, 65536> chunkBuf_;

  SseCallbacks callbacks_;
  SseStreamParser sseParser_;
  std::chrono::steady_clock::duration idleTimeout_;
  bool started_ = false;
  bool closed_ = false;

public:
  Impl(
    net::io_context &ioc,
    SseCallbacks callbacks,
    ssl::context *sslCtx,
    std::chrono::steady_clock::duration idleTimeout)
      : strand_(net::make_strand(ioc))
      , resolver_(strand_)
      , stream_(sslCtx ? StreamVariant(std::in_place_type<SslStream>, strand_, *sslCtx)
                       : StreamVariant(std::in_place_type<TcpStream>, strand_))
      , callbacks_(std::move(callbacks))
      , sseParser_(
            [this](const SseFrameView& frame)
            {
                if (not closed_ and callbacks_.onFrame)
                {
                    callbacks_.onFrame(frame);
                }
            }),
        idleTimeout_(idleTimeout)
  {
    // Disable the default 8 MB body limit
    parser_.body_limit((std::numeric_limits<std::uint64_t>::max)());
  }

  void run(
      std::string host,
      std::string port,
      std::string target,
      std::string lastEventId)
  {
    net::post(strand_,
              [self = shared_from_this(),
              host = std::move(host),
              port = std::move(port),
              target = std::move(target),
              lastEventId = std::move(lastEventId)]() mutable
              {
                self->startSession(
                    std::move(host),
                    std::move(port),
                    std::move(target),
                    std::move(lastEventId));
              });
  }

  void stop()
  {
    net::post(strand_,
              [self = shared_from_this()]()
              {
                self->finishClose();
              });
  }

private:
  TcpStream& lowestStream()
  {
    return std::visit(
        [](auto& s) -> TcpStream&
        {
          return beast::get_lowest_layer(s);
        },
        stream_);
  }

  template <typename Fn> decltype(auto) visitStream(Fn&& fn)
  {
    return std::visit(std::forward<Fn>(fn), stream_);
  }

  static bool isEventStreamContentType(std::string_view contentType)
  {
    auto semi = contentType.find(';');
    std::string_view mediaType = (semi == std::string_view::npos)
                                     ? contentType
                                     : contentType.substr(0, semi);

    while (not mediaType.empty() and
           (mediaType.front() == ' ' or mediaType.front() == '\t'))
    {
      mediaType.remove_prefix(1);
    }
    while (not mediaType.empty() and
           (mediaType.back() == ' ' or mediaType.back() == '\t'))
    {
      mediaType.remove_suffix(1);
    }

    constexpr std::string_view expected = "text/event-stream";
    // TODO: maybe covert mediaType to lower case
    return mediaType == expected;
  }

  void startSession(
      std::string host,
      std::string port,
      std::string target,
      std::string lastEventId)
  {
    if (closed_ or started_)
    {
      return;
    }
    started_ = true;
    host_ = std::move(host);

    const bool isTls = std::holds_alternative<SslStream>(stream_);
    const std::string_view defaultPort = isTls ? "443" : "80";

    req_.version(11);
    req_.method(http::verb::get);
    req_.target(target);
    if (not port.empty() and port != defaultPort)
    {
      req_.set(http::field::host, host_ + ":" + port);
    }
    else
    {
      req_.set(http::field::host, host_);
    }
    req_.set(http::field::user_agent, BOOST_BEAST_VERSION_STRING);
    req_.set(http::field::accept, "text/event-stream");
    req_.set(http::field::cache_control, "no-cache");

    if (not lastEventId.empty())
    {
      req_.set("Last-Event-ID", lastEventId);
    }

    resolver_.async_resolve(
        host_,
        port,
        beast::bind_front_handler(&Impl::onResolve, shared_from_this()));
  }

  void onResolve(beast::error_code ec, tcp::resolver::results_type results)
  {
    if (closed_)
    {
      return;
    }
    if (ec)
    {
      return finishError(ec, "resolve");
    }

    lowestStream().expires_after(connectTimeout);
    lowestStream().async_connect(
        results,
        beast::bind_front_handler(&Impl::onConnect, shared_from_this()));
  }

  void onConnect(beast::error_code ec,
                 tcp::resolver::results_type::endpoint_type)
  {
    if (closed_)
    {
      return;
    }
    if (ec)
    {
      return finishError(ec, "connect");
    }

    beast::error_code keepAliveEc;
    const auto _ = lowestStream().socket().set_option(net::socket_base::keep_alive(true), keepAliveEc);

    if (auto* sslStream = std::get_if<SslStream>(&stream_))
    {
      if (not SSL_set_tlsext_host_name(sslStream->native_handle(), host_.c_str()))
      {
        beast::error_code sniEc{static_cast<int>(::ERR_get_error()), net::error::get_ssl_category()};
        return finishError(sniEc, "tls_sni");
      }

      beast::error_code verifyEc;
      const auto _ = sslStream->set_verify_mode(ssl::verify_peer, verifyEc);
      if (verifyEc)
      {
        return finishError(verifyEc, "tls_verify_mode");
      }

      const auto _ = sslStream->set_verify_callback(ssl::host_name_verification(host_), verifyEc);
      if (verifyEc)
      {
        return finishError(verifyEc, "tls_verify_callback");
      }

      lowestStream().expires_after(connectTimeout);
      sslStream->async_handshake(
          ssl::stream_base::client,
          beast::bind_front_handler(&Impl::onHandshake, shared_from_this()));
      return;
    }

    sendRequest();
  }

  void onHandshake(beast::error_code ec)
  {
    if (closed_)
    {
      return;
    }
    if (ec)
    {
      return finishError(ec, "tls_handshake");
    }

    sendRequest();
  }

  void sendRequest()
  {
    lowestStream().expires_after(connectTimeout);
    visitStream(
        [this](auto& stream)
        {
          http::async_write(
              stream,
              req_,
              beast::bind_front_handler(&Impl::onWrite, shared_from_this()));
        });
  }

  void onWrite(beast::error_code ec, std::size_t)
  {
    if (closed_)
    {
      return;
    }
    if (ec)
    {
      return finishError(ec, "write");
    }

    lowestStream().expires_after(connectTimeout);
    visitStream(
        [this](auto& stream)
        {
          http::async_read_header(
              stream,
              buffer_,
              parser_,
              beast::bind_front_handler(&Impl::onReadHeader, shared_from_this()));
        });
  }

  void onReadHeader(beast::error_code ec, std::size_t)
  {
    if (closed_)
    {
      return;
    }
    if (ec)
    {
      return finishError(ec, "read_header");
    }

    if (parser_.get().result() != http::status::ok)
    {
      return finishError(http::error::bad_status, "http_status");
    }

    if (not isEventStreamContentType(parser_.get()[http::field::content_type]))
    {
      return finishError(boost::system::errc::make_error_code(boost::system::errc::protocol_error), "content_type");
    }

    doReadSome();
  }

  void doReadSome()
  {
    if (closed_)
    {
      return;
    }

    if (idleTimeout_ > std::chrono::steady_clock::duration::zero())
    {
      lowestStream().expires_after(idleTimeout_);
    }
    else
    {
      lowestStream().expires_never();
    }

    parser_.get().body().data = chunkBuf_.data();
    parser_.get().body().size = chunkBuf_.size();

    visitStream(
        [this](auto& stream)
        {
          http::async_read_some(
              stream,
              buffer_,
              parser_,
              beast::bind_front_handler(&Impl::onReadSome, shared_from_this()));
        });
  }

  void onReadSome(beast::error_code ec, std::size_t)
  {
    if (closed_)
    {
      return;
    }
    // chunkBuf_ is full and needs to be drained
    if (ec == http::error::need_buffer)
    {
      ec = {};
    }
    // a clean stream termination by the server
    if (ec and ec != http::error::end_of_stream)
    {
      return finishError(ec, "read_some");
    }

    std::size_t bytesReceived = chunkBuf_.size() - parser_.get().body().size;

    if (bytesReceived > 0)
    {
      if (not sseParser_.feed(std::string_view(chunkBuf_.data(), bytesReceived)))
      {
        return finishError(net::error::message_size, "frame_too_large");
      }
    }
    if (ec == http::error::end_of_stream or parser_.is_done())
    {
      finishClose();
    }
    else
    {
      doReadSome();
    }
  }

  void shutdownSocket()
  {
    beast::error_code ec;
    resolver_.cancel();
    auto &lowest = lowestStream();
    lowest.expires_never();
    const auto _ = lowest.socket().shutdown(tcp::socket::shutdown_both, ec);
    lowest.close();
  }

  void finishError(beast::error_code ec, std::string_view stage)
  {
    if (closed_)
    {
      return;
    }
    closed_ = true;
    shutdownSocket();
    if (callbacks_.onError)
    {
      callbacks_.onError(ec, stage);
    }
  }

  void finishClose()
  {
    if (closed_)
    {
      return;
    }
    closed_ = true;
    shutdownSocket();
    if (callbacks_.onClose)
    {
      callbacks_.onClose();
    }
  }
};

std::shared_ptr<SseClient>
SseClient::create(
    net::io_context& ioc,
    SseCallbacks callbacks,
    ssl::context* sslCtx,
    std::chrono::steady_clock::duration idleTimeout)
{
  return std::shared_ptr<SseClient>(
      new SseClient(ioc, std::move(callbacks), sslCtx, idleTimeout));
}

SseClient::SseClient(
    net::io_context& ioc,
    SseCallbacks callbacks,
    ssl::context* sslCtx,
    std::chrono::steady_clock::duration idleTimeout)
    : impl_(std::make_shared<Impl>(ioc, std::move(callbacks), sslCtx, idleTimeout))
{
}

SseClient::~SseClient() = default;

void SseClient::run(
    std::string host,
    std::string port,
    std::string target,
    std::string lastEventId)
{
  impl_->run(
      std::move(host),
      std::move(port),
      std::move(target),
      std::move(lastEventId));
}

void SseClient::stop()
{
  impl_->stop();
}
