#include "sse_parser.hpp"

#include <charconv>
#include <system_error>

SseStreamParser::SseStreamParser(
    FrameCallback onFrame,
    std::size_t initialCapacity,
    std::size_t maxBufferSize)
    : onFrame_(std::move(onFrame))
    , initialCapacity_(initialCapacity)
    , maxBufferSize_(maxBufferSize)
{
  accumulator_.reserve(initialCapacity_);
}

bool SseStreamParser::feed(std::string_view chunk)
{
  if (chunk.empty())
  {
    return true;
  }

  if (chunk.size() > maxBufferSize_ or
      accumulator_.size() > maxBufferSize_ - chunk.size())
  {
    return false;
  }

  // Rewind up to 3 bytes so we catch a 4-byte delimiter (\r\n\r\n) split across
  // consecutive reads, without rescanning the whole buffer from 0 every time.
  std::size_t scanPos = accumulator_.size() >= 3 ? accumulator_.size() - 3 : 0;
  accumulator_.append(chunk.data(), chunk.size());

  std::size_t consumed = 0;
  std::string_view buf(accumulator_);
  while (consumed < buf.size())
  {
    auto sep = findFrameDelimiter(buf, scanPos);
    if (not sep)
    {
      break;
    }

    auto [delimPos, delimLen] = *sep;
    std::string_view rawFrame = buf.substr(consumed, delimPos - consumed);
    parseAndEmit(rawFrame);

    consumed = delimPos + delimLen;
    scanPos = consumed;
  }

  if (consumed > 0)
  {
    if (consumed == accumulator_.size())
    {
      accumulator_.clear();
    }
    else
    {
      accumulator_.erase(0, consumed);
    }

    if (accumulator_.capacity() > initialCapacity_ * 4 and
        accumulator_.size() <= initialCapacity_)
    {
      accumulator_.shrink_to_fit();
      accumulator_.reserve(initialCapacity_);
    }
  }

  return true;
}

std::optional<std::pair<std::size_t, std::size_t>>
SseStreamParser::findFrameDelimiter(std::string_view buf, std::size_t startPos)
{
  for (std::size_t i = startPos; i < buf.size(); ++i)
  {
    if (buf[i] == '\n')
    {
      if (i + 1 < buf.size())
      {
        if (buf[i + 1] == '\n')
        {
          return std::make_pair(i, 2); // \n\n
        }
        if (buf[i + 1] == '\r')
        {
          if (i + 2 < buf.size() and buf[i + 2] == '\n')
          {
            return std::make_pair(i, 3); // \n\r\n
          }
          return std::make_pair(i, 2); // \n\r
        }
      }
    }
    else if (buf[i] == '\r')
    {
      if (i + 1 < buf.size())
      {
        if (buf[i + 1] == '\r')
        {
          if (i + 2 < buf.size() and buf[i + 2] == '\n')
          {
            return std::make_pair(i, 3); // \r\r\n
          }
          return std::make_pair(i, 2); // \r\r
        }
        if (buf[i + 1] == '\n' and i + 2 < buf.size())
        {
          if (buf[i + 2] == '\n')
          {
            return std::make_pair(i, 3); // \r\n\n
          }
          if (buf[i + 2] == '\r')
          {
            if (i + 3 < buf.size() and buf[i + 3] == '\n')
            {
              return std::make_pair(i, 4); // \r\n\r\n
            }
            return std::make_pair(i, 3); // \r\n\r
          }
        }
      }
    }
  }
  return std::nullopt;
}

void SseStreamParser::parseAndEmit(std::string_view block)
{
  SseFrameView frame{};
  std::string_view firstData;
  bool hasData = false;
  bool hasMultipleData = false;
  multilineData_.clear();

  std::size_t pos = 0;
  while (pos < block.size())
  {
    std::size_t eol = block.find_first_of("\r\n", pos);
    std::string_view line = (eol == std::string_view::npos)
                                ? block.substr(pos)
                                : block.substr(pos, eol - pos);

    // Skip empty lines and SSE comments (lines starting with ':')
    if (not line.empty() and line.front() != ':')
    {
      std::size_t colon = line.find(':');
      std::string_view field =
          (colon == std::string_view::npos) ? line : line.substr(0, colon);
      std::string_view value = (colon == std::string_view::npos)
                                   ? std::string_view{}
                                   : line.substr(colon + 1);
      if (not value.empty() and value.front() == ' ')
      {
        value.remove_prefix(1);
      }

      if (field == "event")
      {
        frame.event = value;
      }
      else if (field == "id")
      {
        // ignore 'id' fields containing U+0000 NULL
        if (value.find('\0') == std::string_view::npos)
        {
          frame.id = value;
        }
      }
      else if (field == "retry")
      {
        std::uint64_t val = 0;
        auto [ptr, ec] =
            std::from_chars(value.data(), value.data() + value.size(), val);
        if (ec == std::errc{} and ptr == value.data() + value.size())
        {
          frame.retry = val;
        }
      }
      else if (field == "data")
      {
        // Single data line stays zero-copy, multiple data lines are joined with '\n'
        if (not hasData)
        {
          firstData = value;
          hasData = true;
        }
        else
        {
          if (not hasMultipleData)
          {
            multilineData_.assign(firstData.data(), firstData.size());
            hasMultipleData = true;
          }
          multilineData_.push_back('\n');
          multilineData_.append(value.data(), value.size());
        }
      }
    }

    if (eol == std::string_view::npos)
    {
      break;
    }

    pos = eol + 1;

    if (block[eol] == '\r' and pos < block.size() and block[pos] == '\n')
    {
      ++pos;
    }
  }

  // Per SSE spec, an event is dispatched only if at least one 'data' field was present (even when its value is empty).
  if (hasData and onFrame_)
  {
    frame.data = hasMultipleData ? std::string_view(multilineData_) : firstData;
    onFrame_(frame);
  }

  if (multilineData_.capacity() > initialCapacity_ * 4)
  {
    multilineData_.clear();
    multilineData_.shrink_to_fit();
  }
}
