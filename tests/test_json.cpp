/*
 * Playing Right Now
 * Copyright (C) 2026 Smokelweiss
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "test_framework.hpp"

#include "core/json_lite.hpp"

PRN_TEST(json_parses_media_payload)
{
  const std::string text =
      "{\"type\":\"data\",\"diff\":false,\"payload\":{\"title\":\"Song \\\"A\\\"\","
      "\"artist\":\"Artist\",\"duration\":212.5,\"playing\":true,\"bundleIdentifier\":"
      "\"com.spotify.client\",\"genre\":[\"Pop\",\"Rock\"]}}";
  prn::jsonlite::Value root;
  PRN_CHECK(prn::jsonlite::parse(text, root));
  PRN_CHECK(root.get_string("type") == "data");
  const prn::jsonlite::Value *payload = root.get("payload");
  PRN_CHECK(payload && payload->is_object());
  PRN_CHECK(payload->get_string("title") == "Song \"A\"");
  PRN_CHECK(payload->get_string("artist") == "Artist");
  PRN_CHECK(payload->get_number("duration") > 212.4);
  PRN_CHECK(payload->get_bool("playing"));
  PRN_CHECK(payload->get_string_array("genre").size() == 2);
}

PRN_TEST(json_rejects_malformed_input)
{
  prn::jsonlite::Value v;
  PRN_CHECK(!prn::jsonlite::parse("{", v));
  PRN_CHECK(!prn::jsonlite::parse("{\"a\":1,}", v));
  PRN_CHECK(!prn::jsonlite::parse("nul", v));
  PRN_CHECK(!prn::jsonlite::parse("\"unterminated", v));
}

PRN_TEST(json_handles_unicode_escapes_and_surrogates)
{
  prn::jsonlite::Value v;
  PRN_CHECK(prn::jsonlite::parse("\"\\u00e9 \\ud83c\\udfb5\"", v));
  PRN_CHECK(v.string == "\xC3\xA9 \xF0\x9F\x8E\xB5");
}

PRN_TEST(json_escape_roundtrip)
{
  const std::string raw = "a\"b\\c\nd";
  const std::string escaped = prn::jsonlite::escape(raw);
  prn::jsonlite::Value v;
  PRN_CHECK(prn::jsonlite::parse("\"" + escaped + "\"", v));
  PRN_CHECK(v.string == raw);
}

PRN_TEST(json_missing_keys_are_empty)
{
  prn::jsonlite::Value v;
  PRN_CHECK(prn::jsonlite::parse("{}", v));
  PRN_CHECK(v.get_string("title").empty());
  PRN_CHECK(v.get_number("duration") == 0.0);
  PRN_CHECK(!v.get_bool("playing"));
}
