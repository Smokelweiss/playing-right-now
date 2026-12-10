/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Minimal JSON reader for platform helpers that emit small JSON documents
 * (macOS MediaRemote adapter, browser extension host). It is deliberately
 * dependency-free: the plugin builds offline with no third-party libraries.
 *
 * Supported: objects, arrays, strings (with \uXXXX escapes), numbers, true,
 * false, null. Parsing a document yields a tree; accessors are non-throwing
 * and return empty values for missing keys.
 */
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace prn::jsonlite {

struct Value;
using Object = std::map<std::string, Value>;
using Array = std::vector<Value>;

struct Value {
  enum class Type { Null, Bool, Number, String, Object, Array };

  Type type{Type::Null};
  bool boolean{false};
  double number{0.0};
  std::string string;
  std::shared_ptr<Object> object;
  std::shared_ptr<Array> array;

  bool is_null() const { return type == Type::Null; }
  bool is_object() const { return type == Type::Object; }
  bool is_array() const { return type == Type::Array; }

  // Object lookups: null for a missing key or a non-object value.
  const Value *get(const std::string &key) const;
  std::string get_string(const std::string &key) const;
  double get_number(const std::string &key) const;
  bool get_bool(const std::string &key) const;
  std::vector<std::string> get_string_array(const std::string &key) const;
};

// Returns false on malformed input; `out` is only written on success.
bool parse(const std::string &text, Value &out);

// Escapes a UTF-8 string for embedding into a JSON document.
std::string escape(const std::string &value);

} // namespace prn::jsonlite
