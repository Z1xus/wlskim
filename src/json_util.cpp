#include "json_util.hpp"

#include <cctype>
#include <charconv>
#include <cstdlib>
#include <glib.h>
#include <string_view>

size_t skip_ws(const std::string &s, size_t i) {
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) {
    ++i;
  }
  return i;
}

bool parse_json_string(const std::string &s, size_t &i, std::string &out) {
  if (i >= s.size() || s[i] != '"') {
    return false;
  }
  ++i;
  out.clear();
  while (i < s.size()) {
    char c = s[i++];
    if (c == '"') {
      return true;
    }
    if (c == '\\' && i < s.size()) {
      char e = s[i++];
      switch (e) {
      case '"':
      case '\\':
      case '/':
        out.push_back(e);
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
      case 'b':
        out += '\b';
        break;
      case 'f':
        out += '\f';
        break;
      case 'u': {
        auto code = [&](unsigned &cp) {
          if (i + 4 > s.size())
            return false;
          const char *end = s.data() + i + 4;
          auto r = std::from_chars(s.data() + i, end, cp, 16);
          i += 4;
          return r.ec == std::errc{} && r.ptr == end;
        };
        unsigned cp;
        if (!code(cp))
          return false;
        if (cp >= 0xd800 && cp <= 0xdbff) {
          if (s.compare(i, 2, "\\u"))
            return false;
          i += 2;
          unsigned lo;
          if (!code(lo) || lo < 0xdc00 || lo > 0xdfff)
            return false;
          cp = 0x10000 + ((cp - 0xd800) << 10) + lo - 0xdc00;
        }
        if (!g_unichar_validate(cp))
          return false;
        char buf[6];
        int length = g_unichar_to_utf8(cp, buf);
        out.append(buf, length);
        break;
      }
      default:
        return false;
      }
    } else {
      out.push_back(c);
    }
  }
  return false;
}

size_t skip_json_value(const std::string &s, size_t i) {
  i = skip_ws(s, i);
  if (i >= s.size()) {
    return i;
  }
  if (s[i] == '"') {
    std::string dummy;
    parse_json_string(s, i, dummy);
    return i;
  }
  if (s[i] == '{' || s[i] == '[') {
    char open = s[i];
    char close = (open == '{') ? '}' : ']';
    int depth = 0;
    while (i < s.size()) {
      if (s[i] == '"') {
        std::string dummy;
        parse_json_string(s, i, dummy);
        continue;
      }
      if (s[i] == open) {
        ++depth;
      } else if (s[i] == close) {
        --depth;
        if (depth == 0) {
          return i + 1;
        }
      }
      ++i;
    }
    return i;
  }
  while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' && !std::isspace(static_cast<unsigned char>(s[i]))) {
    ++i;
  }
  return i;
}

bool find_key_in_object(const std::string &s, size_t obj_start, size_t obj_end, const char *target,
                               size_t &val_pos) {
  size_t i = skip_ws(s, obj_start);
  if (i >= obj_end || s[i] != '{') {
    return false;
  }
  ++i;
  while (i < obj_end) {
    i = skip_ws(s, i);
    if (i >= obj_end || s[i] == '}') {
      return false;
    }
    std::string key;
    if (!parse_json_string(s, i, key)) {
      return false;
    }
    i = skip_ws(s, i);
    if (i >= obj_end || s[i] != ':') {
      return false;
    }
    i = skip_ws(s, i + 1);
    if (key == target) {
      val_pos = i;
      return true;
    }
    i = skip_json_value(s, i);
    i = skip_ws(s, i);
    if (i < obj_end && s[i] == ',') {
      ++i;
    }
  }
  return false;
}

bool get_string(const std::string &s, size_t a, size_t b, const char *key, std::string &out) {
  size_t vp = 0;
  if (!find_key_in_object(s, a, b, key, vp)) {
    return false;
  }
  return parse_json_string(s, vp, out);
}

bool get_bool(const std::string &s, size_t a, size_t b, const char *key, bool &out) {
  size_t vp = 0;
  if (!find_key_in_object(s, a, b, key, vp)) {
    return false;
  }
  if (s.compare(vp, 4, "true") == 0) {
    out = true;
    return true;
  }
  if (s.compare(vp, 5, "false") == 0) {
    out = false;
    return true;
  }
  return false;
}

bool get_int(const std::string &s, size_t a, size_t b, const char *key, int &out) {
  size_t vp = 0;
  if (!find_key_in_object(s, a, b, key, vp)) {
    return false;
  }
  char *end = nullptr;
  long v = std::strtol(s.c_str() + vp, &end, 10);
  if (end == s.c_str() + vp) {
    return false;
  }
  out = static_cast<int>(v);
  return true;
}
