#include "Json.h"

#include <cctype>
#include <cstdlib>
#include <cstring>

namespace murphy
{
namespace
{
const Json& nullValue()
{
  static const Json kNull;
  return kNull;
}
const std::string& emptyText()
{
  static const std::string kEmpty;
  return kEmpty;
}

class Parser
{
public:
  explicit Parser(const std::string& text) : s_(text), pos_(0), depth_(0) {}

  bool parseDocument(Json& out)
  {
    skipWs();
    if (!parseValue(out)) return false;
    skipWs();
    if (pos_ != s_.size()) return fail("trailing characters after JSON value");
    return true;
  }

  std::string error_;

private:
  const std::string& s_;
  size_t pos_;
  int depth_;

  bool fail(const char* msg)
  {
    if (error_.empty())
    {
      error_ = msg;
      error_ += " (offset ";
      error_ += std::to_string(static_cast<unsigned long long>(pos_));
      error_ += ")";
    }
    return false;
  }

  void skipWs()
  {
    while (pos_ < s_.size())
    {
      const char c = s_[pos_];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos_;
      else break;
    }
  }

  bool parseValue(Json& out)
  {
    if (depth_ > 64) return fail("JSON nesting too deep");
    if (pos_ >= s_.size()) return fail("unexpected end of JSON");
    const char c = s_[pos_];
    if (c == '{') return parseObject(out);
    if (c == '[') return parseArray(out);
    if (c == '"')
    {
      std::string str;
      if (!parseString(str)) return false;
      out = Json(str);
      return true;
    }
    if (c == 't')
    {
      if (s_.compare(pos_, 4, "true") == 0) { pos_ += 4; out = Json(true); return true; }
      return fail("invalid literal");
    }
    if (c == 'f')
    {
      if (s_.compare(pos_, 5, "false") == 0) { pos_ += 5; out = Json(false); return true; }
      return fail("invalid literal");
    }
    if (c == 'n')
    {
      if (s_.compare(pos_, 4, "null") == 0) { pos_ += 4; out = Json(); return true; }
      return fail("invalid literal");
    }
    if (c == '-' || (c >= '0' && c <= '9')) return parseNumber(out);
    return fail("unexpected character");
  }

  bool parseNumber(Json& out)
  {
    const size_t start = pos_;
    if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
    size_t digits = 0;
    while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') { ++pos_; ++digits; }
    if (digits == 0) return fail("invalid number");
    if (pos_ < s_.size() && s_[pos_] == '.')
    {
      ++pos_;
      size_t frac = 0;
      while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') { ++pos_; ++frac; }
      if (frac == 0) return fail("invalid number fraction");
    }
    if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E'))
    {
      ++pos_;
      if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
      size_t exp = 0;
      while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') { ++pos_; ++exp; }
      if (exp == 0) return fail("invalid number exponent");
    }
    const std::string num = s_.substr(start, pos_ - start);
    char* endp = nullptr;
    const double v = std::strtod(num.c_str(), &endp);
    if (endp == nullptr || *endp != '\0') return fail("invalid number");
    out = Json(v);
    return true;
  }

  bool parseHex4(unsigned& out)
  {
    if (pos_ + 4 > s_.size()) return fail("incomplete unicode escape");
    unsigned v = 0;
    for (int i = 0; i < 4; ++i)
    {
      const char c = s_[pos_++];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
      else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
      else return fail("invalid unicode escape");
    }
    out = v;
    return true;
  }

  static void appendUtf8(std::string& out, unsigned cp)
  {
    if (cp <= 0x7F)
    {
      out.push_back(static_cast<char>(cp));
    }
    else if (cp <= 0x7FF)
    {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    else if (cp <= 0xFFFF)
    {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    else
    {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }

  bool parseString(std::string& out)
  {
    if (pos_ >= s_.size() || s_[pos_] != '"') return fail("expected string");
    ++pos_;
    while (pos_ < s_.size())
    {
      const unsigned char c = static_cast<unsigned char>(s_[pos_++]);
      if (c == '"') return true;
      if (c == '\\')
      {
        if (pos_ >= s_.size()) return fail("unterminated escape");
        const char e = s_[pos_++];
        switch (e)
        {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'b': out.push_back('\b'); break;
          case 'f': out.push_back('\f'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          case 'u':
          {
            unsigned cp = 0;
            if (!parseHex4(cp)) return false;
            if (cp >= 0xD800 && cp <= 0xDBFF)
            {
              if (pos_ + 1 < s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u')
              {
                const size_t save = pos_;
                pos_ += 2;
                unsigned lo = 0;
                if (parseHex4(lo) && lo >= 0xDC00 && lo <= 0xDFFF)
                  cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                else
                  pos_ = save;
              }
            }
            appendUtf8(out, cp);
            break;
          }
          default:
            return fail("invalid escape character");
        }
      }
      else if (c < 0x20)
      {
        return fail("control character in string");
      }
      else
      {
        out.push_back(static_cast<char>(c));
      }
    }
    return fail("unterminated string");
  }

  bool parseArray(Json& out)
  {
    ++pos_;  // '['
    ++depth_;
    out = Json::makeArray();
    skipWs();
    if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; --depth_; return true; }
    while (true)
    {
      skipWs();
      Json elem;
      if (!parseValue(elem)) return false;
      out.push(elem);
      skipWs();
      if (pos_ >= s_.size()) return fail("unterminated array");
      if (s_[pos_] == ',') { ++pos_; continue; }
      if (s_[pos_] == ']') { ++pos_; --depth_; return true; }
      return fail("expected ',' or ']' in array");
    }
  }

  bool parseObject(Json& out)
  {
    ++pos_;  // '{'
    ++depth_;
    out = Json::makeObject();
    skipWs();
    if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; --depth_; return true; }
    while (true)
    {
      skipWs();
      std::string key;
      if (!parseString(key)) return false;
      skipWs();
      if (pos_ >= s_.size() || s_[pos_] != ':') return fail("expected ':' after object key");
      ++pos_;
      skipWs();
      Json val;
      if (!parseValue(val)) return false;
      out.set(key, val);
      skipWs();
      if (pos_ >= s_.size()) return fail("unterminated object");
      if (s_[pos_] == ',') { ++pos_; continue; }
      if (s_[pos_] == '}') { ++pos_; --depth_; return true; }
      return fail("expected ',' or '}' in object");
    }
  }
};
}  // namespace

Json Json::makeArray()
{
  Json j;
  j.type_ = Type::Array;
  return j;
}

Json Json::makeObject()
{
  Json j;
  j.type_ = Type::Object;
  return j;
}

Json Json::parse(const std::string& text, std::string* err)
{
  Parser parser(text);
  Json out;
  if (!parser.parseDocument(out))
  {
    if (err) *err = parser.error_;
    return Json();
  }
  return out;
}

const std::string& Json::asString() const
{
  return type_ == Type::String ? str_ : emptyText();
}

bool Json::has(const std::string& key) const
{
  return type_ == Type::Object && obj_.find(key) != obj_.end();
}

const Json& Json::get(const std::string& key) const
{
  if (type_ == Type::Object)
  {
    const auto it = obj_.find(key);
    if (it != obj_.end()) return it->second;
  }
  return nullValue();
}

const Json& Json::at(size_t index) const
{
  if (type_ == Type::Array && index < arr_.size()) return arr_[index];
  return nullValue();
}

size_t Json::size() const
{
  if (type_ == Type::Array) return arr_.size();
  if (type_ == Type::Object) return obj_.size();
  return 0;
}

void Json::push(const Json& v)
{
  if (type_ == Type::Array) arr_.push_back(v);
}

void Json::set(const std::string& key, const Json& v)
{
  if (type_ == Type::Object) obj_[key] = v;
}
}  // namespace murphy
