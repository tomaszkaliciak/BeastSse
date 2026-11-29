#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "sse_types.hpp"

class SseStreamParser
{
public:
  using FrameCallback = std::function<void(const SseFrameView& )>;

  static constexpr std::size_t defaultInitialCapacity = 64 * 1024;
  static constexpr std::size_t defaultMaxBufferSize = 16 * 1024 * 1024;

  explicit SseStreamParser(FrameCallback onFrame,
                           std::size_t initialCapacity = defaultInitialCapacity,
                           std::size_t maxBufferSize = defaultMaxBufferSize);

  bool feed(std::string_view chunk);

private:
  static std::optional<std::pair<std::size_t, std::size_t>>
  findFrameDelimiter(std::string_view buf, std::size_t startPos);

  void parseAndEmit(std::string_view block);

  FrameCallback onFrame_;
  std::size_t initialCapacity_;
  std::size_t maxBufferSize_;
  std::string accumulator_;
  std::string multilineData_;
};
