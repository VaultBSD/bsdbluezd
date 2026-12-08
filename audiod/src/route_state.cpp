/* SPDX-License-Identifier: BSD-3-Clause */
#include "audiod/route_state.hpp"

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>

namespace bsdbluez::audiod {

  namespace {

    void appendJsonEscaped(std::string& out, std::string_view s) {
      out.push_back('"');
      for (const char rawCh : s) {
        const auto ch = static_cast<unsigned char>(rawCh);
        switch (ch) {
        case '"':
          out += "\\\"";
          break;
        case '\\':
          out += "\\\\";
          break;
        case '\b':
          out += "\\b";
          break;
        case '\f':
          out += "\\f";
          break;
        case '\n':
          out += "\\n";
          break;
        case '\r':
          out += "\\r";
          break;
        case '\t':
          out += "\\t";
          break;
        default:
          if (ch < 0x20U) {
            static constexpr char kHex[] = "0123456789abcdef";
            out += "\\u00";
            out.push_back(kHex[(ch >> 4U) & 0x0FU]);
            out.push_back(kHex[ch & 0x0FU]);
          } else {
            out.push_back(static_cast<char>(ch));
          }
          break;
        }
      }
      out.push_back('"');
    }

    class JsonCursor {
    public:
      explicit JsonCursor(std::string_view sv) noexcept : m_sv(sv) {}

      void skipWs() noexcept {
        while (m_pos < m_sv.size() && std::isspace(static_cast<unsigned char>(m_sv[m_pos])) != 0) {
          ++m_pos;
        }
      }

      [[nodiscard]] bool consume(char expected) noexcept {
        skipWs();
        if (m_pos < m_sv.size() && m_sv[m_pos] == expected) {
          ++m_pos;
          return true;
        }
        return false;
      }

      [[nodiscard]] char peek() noexcept {
        skipWs();
        return (m_pos < m_sv.size()) ? m_sv[m_pos] : '\0';
      }

      [[nodiscard]] std::optional<std::string> parseString() {
        skipWs();
        if (m_pos >= m_sv.size() || m_sv[m_pos] != '"') {
          return std::nullopt;
        }
        ++m_pos;
        std::string out;
        while (m_pos < m_sv.size()) {
          const char ch = m_sv[m_pos++];
          if (ch == '"') {
            return out;
          }
          if (ch == '\\') {
            if (m_pos >= m_sv.size()) {
              return std::nullopt;
            }
            const char esc = m_sv[m_pos++];
            switch (esc) {
            case '"':
            case '\\':
            case '/':
              out.push_back(esc);
              break;
            case 'b':
              out.push_back('\b');
              break;
            case 'f':
              out.push_back('\f');
              break;
            case 'n':
              out.push_back('\n');
              break;
            case 'r':
              out.push_back('\r');
              break;
            case 't':
              out.push_back('\t');
              break;
            case 'u': {
              if (m_pos + 4 > m_sv.size()) {
                return std::nullopt;
              }
              std::uint32_t cp = 0U;
              for (int i = 0; i < 4; ++i) {
                const char h = m_sv[m_pos++];
                cp <<= 4U;
                if (h >= '0' && h <= '9') {
                  cp |= static_cast<std::uint32_t>(h - '0');
                } else if (h >= 'a' && h <= 'f') {
                  cp |= static_cast<std::uint32_t>(h - 'a' + 10);
                } else if (h >= 'A' && h <= 'F') {
                  cp |= static_cast<std::uint32_t>(h - 'A' + 10);
                } else {
                  return std::nullopt;
                }
              }
              if (cp < 0x80U) {
                out.push_back(static_cast<char>(cp));
              } else if (cp < 0x800U) {
                out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
                out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
              } else {
                out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
                out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
                out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
              }
              break;
            }
            default:
              return std::nullopt;
            }
          } else {
            out.push_back(ch);
          }
        }
        return std::nullopt;
      }

      [[nodiscard]] std::optional<bool> parseBool() noexcept {
        skipWs();
        if (m_sv.substr(m_pos).starts_with("true")) {
          m_pos += 4;
          return true;
        }
        if (m_sv.substr(m_pos).starts_with("false")) {
          m_pos += 5;
          return false;
        }
        return std::nullopt;
      }

      bool skipValue() {
        skipWs();
        if (m_pos >= m_sv.size()) {
          return false;
        }
        const char ch = m_sv[m_pos];
        if (ch == '"') {
          return parseString().has_value();
        }
        if (ch == '{') {
          ++m_pos;
          if (consume('}')) {
            return true;
          }
          for (;;) {
            if (!parseString().has_value() || !consume(':') || !skipValue()) {
              return false;
            }
            if (consume(',')) {
              continue;
            }
            return consume('}');
          }
        }
        if (ch == '[') {
          ++m_pos;
          if (consume(']')) {
            return true;
          }
          for (;;) {
            if (!skipValue()) {
              return false;
            }
            if (consume(',')) {
              continue;
            }
            return consume(']');
          }
        }
        while (m_pos < m_sv.size()) {
          const char c = m_sv[m_pos];
          if (c == ',' || c == '}' || c == ']' || std::isspace(static_cast<unsigned char>(c)) != 0) {
            break;
          }
          ++m_pos;
        }
        return true;
      }

    private:
      std::string_view m_sv;
      std::size_t m_pos = 0;
    };

  } // namespace

  std::filesystem::path resolveDefaultRouteStatePath() {
    if (const char* xdgState = std::getenv("XDG_STATE_HOME"); xdgState != nullptr && xdgState[0] != '\0') {
      return std::filesystem::path(xdgState) / "bsdbluez" / "audio-route.json";
    }
    if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
      return std::filesystem::path(home) / ".local" / "state" / "bsdbluez" / "audio-route.json";
    }
    return {};
  }

  std::string serializeRouteStateJson(const RouteState& state) {
    std::string out = "{\n  \"preferred_sink\": ";
    appendJsonEscaped(out, state.preferredSink);
    out += ",\n  \"preferred_source\": ";
    appendJsonEscaped(out, state.preferredSource);
    out += ",\n  \"bt_routed\": ";
    out += (state.btRouted ? "true" : "false");
    out += ",\n  \"user_overrode_bt\": ";
    out += (state.userOverrodeBt ? "true" : "false");
    out += "\n}\n";
    return out;
  }

  RouteState parseRouteStateJson(std::string_view jsonText) {
    RouteState state{};
    JsonCursor cur(jsonText);
    if (!cur.consume('{')) {
      return {};
    }
    if (cur.consume('}')) {
      return state;
    }
    for (;;) {
      const auto key = cur.parseString();
      if (!key.has_value() || !cur.consume(':')) {
        return {};
      }
      if (*key == "preferred_sink") {
        const auto v = cur.parseString();
        if (!v.has_value()) {
          return {};
        }
        state.preferredSink = *v;
      } else if (*key == "preferred_source") {
        const auto v = cur.parseString();
        if (!v.has_value()) {
          return {};
        }
        state.preferredSource = *v;
      } else if (*key == "bt_routed") {
        const auto v = cur.parseBool();
        if (!v.has_value()) {
          return {};
        }
        state.btRouted = *v;
      } else if (*key == "user_overrode_bt") {
        const auto v = cur.parseBool();
        if (!v.has_value()) {
          return {};
        }
        state.userOverrodeBt = *v;
      } else {
        if (!cur.skipValue()) {
          return {};
        }
      }
      if (cur.consume(',')) {
        continue;
      }
      if (cur.consume('}')) {
        return state;
      }
      return {};
    }
  }

  RouteState loadRouteState(const std::filesystem::path& path) {
    if (path.empty()) {
      return {};
    }
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
      return {};
    }
    std::ifstream ifs(path, std::ios::in | std::ios::binary);
    if (!ifs.is_open()) {
      return {};
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return parseRouteStateJson(oss.str());
  }

  bool saveRouteStateAtomic(const std::filesystem::path& path, const RouteState& state) {
    if (path.empty()) {
      return false;
    }
    std::error_code ec;
    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty()) {
      std::filesystem::create_directories(parent, ec);
      if (ec) {
        return false;
      }
    }
    const std::filesystem::path tmpPath = path.string() + ".tmp." + std::to_string(static_cast<long>(::getpid()));
    {
      std::ofstream ofs(tmpPath, std::ios::out | std::ios::trunc | std::ios::binary);
      if (!ofs.is_open()) {
        return false;
      }
      const std::string payload = serializeRouteStateJson(state);
      ofs.write(payload.data(), static_cast<std::streamsize>(payload.size()));
      ofs.flush();
      if (!ofs.good()) {
        ofs.close();
        std::filesystem::remove(tmpPath, ec);
        return false;
      }
    }
    std::filesystem::rename(tmpPath, path, ec);
    if (ec) {
      std::filesystem::remove(tmpPath, ec);
      return false;
    }
    return true;
  }

} // namespace bsdbluez::audiod
