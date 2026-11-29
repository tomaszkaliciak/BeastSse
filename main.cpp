#include "sse_client.hpp"

#include <boost/asio/io_context.hpp>

#include <iostream>
#include <string_view>
#include <utility>

int main()
{
  boost::asio::io_context ioc;

  SseCallbacks callbacks;
  callbacks.onFrame = [](const SseFrameView &frame)
  {
    std::cout << "[SSE FRAME] event='"
              << (frame.event.empty() ? "message" : frame.event) << "' id='"
              << frame.id << "' size=" << frame.data.size() << " B\n"
              << "Data: " << frame.data << "\n---\n";
  };
  callbacks.onError = [](boost::beast::error_code ec, std::string_view stage)
  {
    std::cerr << "[SSE ERROR] stage='" << stage << "': " << ec.message()
              << "\n";
  };
  callbacks.onClose = []()
  {
    std::cout << "[SSE CLOSED] Connection closed\n";
  };

  // Optional TLS example:
  // boost::asio::ssl::context sslCtx(boost::asio::ssl::context::tls_client);
  // sslCtx.set_default_verify_paths();
  // auto client = SseClient::create(ioc, std::move(callbacks), &sslCtx);
  // client->run("sse.tools.typinks.com", "443", "/api/story", lastEventId);

  auto client = SseClient::create(ioc, std::move(callbacks));
  client->run("127.0.0.1", "8080", "/");

  ioc.run();
  return 0;
}
