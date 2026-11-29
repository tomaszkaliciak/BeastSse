#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>

#include <boost/beast/core/error.hpp>

struct SseFrameView
{
  std::string_view event;
  std::string_view id;
  std::optional<std::uint64_t> retry;
  std::string_view data;
};

struct SseCallbacks
{
  std::function<void(const SseFrameView& )> onFrame;
  std::function<void(boost::beast::error_code, std::string_view stage)> onError;
  std::function<void()> onClose;
};
