/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core/json_lite.hpp"

#include <cmath>
#include <cstdio>

namespace prn::jsonlite {

namespace {

class Parser {
 public:
  explicit Parser(const std::string &text) : text_(text) {}

  bool parse_document(Value &out)
  {
    skip_ws();
    if (!parse_value(out))
      return false;
    skip_ws();
    return pos_ == text_.size();
  }

 private:
  const std::string &text_;
  size_t pos_{0};

  void skip_ws()
  {
    while (pos_ < text_.size()) {
      const char c = text_[pos_];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
        ++pos_;
      else
        break;
    }
  }

  bool parse_value(Value &out)
  {
    if (pos_ >= text_.size())
      return false;

    switch (text_[pos_]) {
    case '{':
      return parse_object(out);
    case '[':
      return parse_array(out);
    case '"':
      out.type = Value::Type::String;
      return parse_string(out.string);
    case 't':
      if (text_.compare(pos_, 4, "true") != 0)
        return false;
      pos_ += 4;
      out.type = Value::Type::Bool;
      out.boolean = true;
      return true;
    case 'f':
      if (text_.compare(pos_, 5, "false") != 0)
        return false;
      pos_ += 5;
      out.type = Value::Type::Bool;
      out.boolean = false;
      return true;
    case 'n':
      if (text_.compare(pos_, 4, "null") != 0)
        return false;
      pos_ += 4;
      out.type = Value::Type::Null;
      return true;
    default:
      return parse_number(out);
    }
  }

  bool parse_object(Value &out)
  {
    ++pos_; // '{'
    out.type = Value::Type::Object;
    out.object = std::make_shared<Object>();

    skip_ws();
    if (pos_ < text_.size() && text_[pos_] == '}') {
      ++pos_;
      return true;
    }

    while (true) {
      skip_ws();
      std::string key;
      if (!parse_string(key))
        return false;
      skip_ws();
      if (pos_ >= text_.size() || text_[pos_] != ':')
        return false;
      ++pos_;
      skip_ws();

      Value child;
      if (!parse_value(child))
        return false;
      out.object->emplace(std::move(key), std::move(child));

      skip_ws();
      if (pos_ >= text_.size())
        return false;
      if (text_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (text_[pos_] == '}') {
        ++pos_;
        return true;
      }
      return false;
    }
  }

  bool parse_array(Value &out)
  {
    ++pos_; // '['
    out.type = Value::Type::Array;
    out.array = std::make_shared<Array>();

    skip_ws();
    if (pos_ < text_.size() && text_[pos_] == ']') {
      ++pos_;
      return true;
    }

    while (true) {
      skip_ws();
      Value child;
      if (!parse_value(child))
        return false;
      out.array->push_back(std::move(child));

      skip_ws();
      if (pos_ >= text_.size())
        return false;
      if (text_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (text_[pos_] == ']') {
        ++pos_;
        return true;
      }
      return false;
    }
  }

  bool parse_string(std::string &out)
  {
    if (pos_ >= text_.size() || text_[pos_] != '"')
      return false;
    ++pos_;

    out.clear();
    while (pos_ < text_.size()) {
      const char c = text_[pos_];
      if (c == '"') {
        ++pos_;
        return true;
      }
      if (c == '\\') {
        if (pos_ + 1 >= text_.size())
          return false;
        const char esc = text_[pos_ + 1];
        pos_ += 2;
        switch (esc) {
        case '"':
          out += '"';
          break;
        case '\\':
          out += '\\';
          break;
        case '/':
          out += '/';
          break;
        case 'b':
          out += '\b';
          break;
        case 'f':
          out += '\f';
          break;
        case 'n':
          out += '\n';
          break;
        case 'r':
          out += '\r';
          break;
        case 't':
          out += '\t';
          break;
        case 'u':
          if (!parse_unicode(out))
            return false;
          break;
        default:
          return false;
        }
        continue;
      }
      if (static_cast<unsigned char>(c) < 0x20)
        return false;
      out += c;
      ++pos_;
    }
    return false;
  }

  bool parse_unicode(std::string &out)
  {
    if (pos_ + 4 > text_.size())
      return false;
    uint32_t cp = 0;
    for (int i = 0; i < 4; ++i) {
      const char c = text_[pos_];
      ++pos_;
      cp <<= 4;
      if (c >= '0' && c <= '9')
        cp |= static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f')
        cp |= static_cast<uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        cp |= static_cast<uint32_t>(c - 'A' + 10);
      else
        return false;
    }

    // Surrogate pair (JSON permits it; MediaRemote does not emit it, but a
    // malformed document must not produce invalid UTF-8 either).
    if (cp >= 0xD800 && cp <= 0xDBFF) {
      if (pos_ + 6 > text_.size() || text_[pos_] != '\\' || text_[pos_ + 1] != 'u')
        return false;
      pos_ += 2;
      uint32_t low = 0;
      for (int i = 0; i < 4; ++i) {
        const char c = text_[pos_];
        ++pos_;
        low <<= 4;
        if (c >= '0' && c <= '9')
          low |= static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f')
          low |= static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
          low |= static_cast<uint32_t>(c - 'A' + 10);
        else
          return false;
      }
      if (low < 0xDC00 || low > 0xDFFF)
        return false;
      cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
      return false;
    }

    encode_utf8(out, cp);
    return true;
  }

  static void encode_utf8(std::string &out, uint32_t cp)
  {
    if (cp < 0x80) {
      out += static_cast<char>(cp);
    } else if (cp < 0x800) {
      out += static_cast<char>(0xC0 | (cp >> 6));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out += static_cast<char>(0xE0 | (cp >> 12));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
      out += static_cast<char>(0xF0 | (cp >> 18));
      out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    }
  }

  bool parse_number(Value &out)
  {
    const size_t start = pos_;
    if (pos_ < text_.size() && text_[pos_] == '-')
      ++pos_;
    while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9')
      ++pos_;
    if (pos_ < text_.size() && text_[pos_] == '.') {
      ++pos_;
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9')
        ++pos_;
    }
    if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-'))
        ++pos_;
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9')
        ++pos_;
    }
    if (pos_ == start)
      return false;

    out.type = Value::Type::Number;
    out.number = std::atof(text_.substr(start, pos_ - start).c_str());
    return std::isfinite(out.number);
  }
};

} // namespace

const Value *Value::get(const std::string &key) const
{
  if (type != Type::Object || !object)
    return nullptr;
  const auto it = object->find(key);
  return it == object->end() ? nullptr : &it->second;
}

std::string Value::get_string(const std::string &key) const
{
  const Value *v = get(key);
  return v && v->type == Type::String ? v->string : std::string{};
}

double Value::get_number(const std::string &key) const
{
  const Value *v = get(key);
  return v && v->type == Type::Number ? v->number : 0.0;
}

bool Value::get_bool(const std::string &key) const
{
  const Value *v = get(key);
  return v && v->type == Type::Bool && v->boolean;
}

std::vector<std::string> Value::get_string_array(const std::string &key) const
{
  std::vector<std::string> out;
  const Value *v = get(key);
  if (!v || v->type != Type::Array || !v->array)
    return out;
  for (const auto &item : *v->array)
    if (item.type == Type::String)
      out.push_back(item.string);
  return out;
}

bool parse(const std::string &text, Value &out)
{
  Value parsed;
  Parser parser(text);
  if (!parser.parse_document(parsed))
    return false;
  out = std::move(parsed);
  return true;
}

std::string escape(const std::string &value)
{
  std::string out;
  out.reserve(value.size() + 8);
  for (const char c : value) {
    switch (c) {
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
      if (static_cast<unsigned char>(c) < 0x20) {
        char buf[7];
        std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
        out += buf;
      } else if (static_cast<unsigned char>(c) == 0x7F) {
        out += "\\u007f";
      } else {
        out += c;
      }
      break;
    }
  }
  return out;
}

} // namespace prn::jsonlite
