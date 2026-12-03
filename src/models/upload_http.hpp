#pragma once
#include <algorithm>
#include <charconv>
#include <cctype>
#include <string>
#include <string_view>

namespace UploadSession {
struct Request {
  std::string method, path, host, origin, auth, id, contentType;
  size_t length = 0;
};
inline bool validId(const std::string &value) {
  return value.size() == 32 && value.find_first_not_of("0123456789abcdef") == value.npos;
}
// The local service implements a deliberately small, one-request-per-connection
// HTTP/1.1 subset. All files use a fixed Content-Length and opaque request ID.
inline bool parseRequest(std::string_view header, Request &out) {
  auto nextLine = [&]() {
    auto end = header.find("\r\n");
    auto line = header.substr(0, end);
    header.remove_prefix(end == header.npos ? header.size() : end + 2);
    return line;
  };
  auto first = nextLine();
  const auto space = first.find(' '), version = first.rfind(' ');
  if (first.size() > 160 || space == first.npos || version <= space + 1 ||
      first.substr(version + 1) != "HTTP/1.1")
    return false;
  out.method = first.substr(0, space);
  out.path = first.substr(space + 1, version - space - 1);
  bool hasLength = false;
  while (!header.empty()) {
    auto line = nextLine();
    if (line.empty())
      break;
    auto colon = line.find(':');
    if (!colon || colon == line.npos || colon > 64)
      return false;
    std::string key(line.substr(0, colon));
    for (auto &c : key) {
      if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-')
        return false;
      c = std::tolower(static_cast<unsigned char>(c));
    }
    auto val = line.substr(colon + 1);
    while (!val.empty() && (val.front() == ' ' || val.front() == '\t'))
      val.remove_prefix(1);
    while (!val.empty() && (val.back() == ' ' || val.back() == '\t'))
      val.remove_suffix(1);
    if (val.empty() || std::any_of(val.begin(), val.end(), [](unsigned char c) { return c < 32 || c == 127; }))
      return false;
    std::string *field = nullptr;
    if (key == "host")
      field = &out.host;
    else if (key == "origin")
      field = &out.origin;
    else if (key == "authorization")
      field = &out.auth;
    else if (key == "x-request-id")
      field = &out.id;
    else if (key == "content-type")
      field = &out.contentType;
    else if (key == "transfer-encoding" || key == "expect")
      return false;
    else if (key == "content-length") {
      if (hasLength)
        return false;
      auto [end, ec] = std::from_chars(val.data(), val.data() + val.size(), out.length);
      if (ec != std::errc{} || end != val.data() + val.size())
        return false;
      hasLength = true;
    }
    if (field) {
      if (!field->empty() || val.size() > 160)
        return false;
      *field = val;
    }
  }
  return !out.host.empty() && (out.method != "POST" || hasLength);
}
} // namespace UploadSession
