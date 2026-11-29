#pragma once

#include <chrono>
#include <memory>
#include <string>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ssl/context.hpp>

#include "sse_types.hpp"

class SseClient
{
public:
  static constexpr std::chrono::seconds defaultIdleTimeout{30};

  // Pass a non-null sslCtx to enable TLS.
  // Pass idleTimeout <= 0 to disable the inactivity timeout.
  static std::shared_ptr<SseClient> create(
    boost::asio::io_context &ioc,
    SseCallbacks callbacks,
    boost::asio::ssl::context *sslCtx = nullptr,
    std::chrono::steady_clock::duration idleTimeout = defaultIdleTimeout);

  ~SseClient();

  SseClient(const SseClient &) = delete;
  SseClient &operator=(const SseClient &) = delete;

  void run(
    std::string host,
    std::string port,
    std::string target,
    std::string lastEventId = {});

  void stop();

private:
  class Impl;

  SseClient(
    boost::asio::io_context &ioc,
    SseCallbacks callbacks,
    boost::asio::ssl::context *sslCtx,
    std::chrono::steady_clock::duration idleTimeout);

  std::shared_ptr<Impl> impl_;
};
