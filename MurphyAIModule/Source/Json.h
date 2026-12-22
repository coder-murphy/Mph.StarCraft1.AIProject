#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace murphy
{
// Minimal read-only JSON DOM used by the Murphy AI runtime (no external dependencies).
class Json
{
public:
  enum class Type { Null, Bool, Number, String, Array, Object };

  Json() : type_(Type::Null), bool_(false), num_(0.0) {}
  explicit Json(bool b) : type_(Type::Bool), bool_(b), num_(0.0) {}
  explicit Json(double n) : type_(Type::Number), bool_(false), num_(n) {}
  explicit Json(const std::string& s) : type_(Type::String), bool_(false), num_(0.0), str_(s) {}

  static Json makeArray();
  static Json makeObject();

  // Parses a UTF-8 JSON document. Returns Null on failure and fills *err (if non-null).
  static Json parse(const std::string& text, std::string* err = nullptr);

  Type type() const { return type_; }
  bool isNull() const { return type_ == Type::Null; }
  bool isBool() const { return type_ == Type::Bool; }
  bool isNumber() const { return type_ == Type::Number; }
  bool isString() const { return type_ == Type::String; }
  bool isArray() const { return type_ == Type::Array; }
  bool isObject() const { return type_ == Type::Object; }

  bool asBool(bool def = false) const { return type_ == Type::Bool ? bool_ : def; }
  double asNumber(double def = 0.0) const { return type_ == Type::Number ? num_ : def; }
  int asInt(int def = 0) const
  {
    if (type_ != Type::Number) return def;
    return static_cast<int>(num_ >= 0.0 ? num_ + 0.5 : num_ - 0.5);
  }
  const std::string& asString() const;

  bool has(const std::string& key) const;
  const Json& get(const std::string& key) const;  // returns Null if missing / not object
  const Json& at(size_t index) const;             // returns Null if out of range / not array
  size_t size() const;

  // Builders (used by parser and runtime variables)
  void push(const Json& v);
  void set(const std::string& key, const Json& v);

private:
  Type type_;
  bool bool_;
  double num_;
  std::string str_;
  std::vector<Json> arr_;
  std::map<std::string, Json> obj_;
};
}
