// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

/*
** Tests for the changes to src/util/json5pp.hpp, which reads mkxp.json
** and backs HTTPLite::JSON for the game's scripts.
*/

#include "harness.h"

#include "util/json5pp.hpp"

#include <stdexcept>
#include <string>

namespace {

bool parses(const std::string &text)
{
    try {
        json5pp::parse5(text);
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

} // namespace

/* What the VSync option of Pokemon Anil 4 leaves in mkxp.json. */
TEST(json5_reads_mkxp_json_after_vsync_off)
{
    CHECK(parses("{\n"
                 "    \"vsync\": false,\n"
                 "    // The refresh rate\n"
                 "    \"syncToRefreshrate\": false,,\n"
                 "\n"
                 "    // The frame rate\n"
                 "    \"fixedFramerate\": 60\n"
                 "}\n"));
}

TEST(json5_skips_extra_commas_between_members)
{
    const auto value = json5pp::parse5("{\"a\": 1,,, \"b\": 2, , /* c */ ,}");
    const auto &members = value.as_object();
    CHECK_EQ(size_t(2), members.size());
    CHECK_EQ(1, members.at("a").as_integer());
    CHECK_EQ(2, members.at("b").as_integer());
}

TEST(json5_still_rejects_a_comma_in_the_wrong_place)
{
    CHECK(!parses("{,}"));
    CHECK(!parses("{, \"a\": 1}"));
    CHECK(!parses("{\"a\":, 1}"));
    CHECK(!parses("{\"a\",: 1}"));
    CHECK(!parses("{\"a\": 1,,"));
    CHECK(!parses("[1,,2]"));
    CHECK(!parses("[1,,]"));
}
