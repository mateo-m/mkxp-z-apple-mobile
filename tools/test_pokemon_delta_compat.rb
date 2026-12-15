#!/usr/bin/env ruby
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Unit tests for pokemon_delta_compat.rb in a Pokemon Essentials v21
# game that prepends its own Graphics.delta and calls super.
# Run: ruby tools/test_pokemon_delta_compat.rb

require_relative 'assertion_count'

SCRIPT = File.expand_path('../scripts/postload/pokemon_delta_compat.rb', __dir__)

def assert_eq(actual, expected, label)
  asserted
  return if actual == expected

  warn "FAIL: #{label}\n  expected: #{expected.inspect}\n  actual:   #{actual.inspect}"
  exit 1
end

module Essentials
  MKXPZ_VERSION = '2.4.2/c9378cf'.freeze
end

module Graphics
  def self.delta
    500_000
  end
end

module GameFastForward
  def delta
    super * 2
  end
end
Graphics.singleton_class.send(:prepend, GameFastForward)

# The second load is an RGSS reset, which runs the postload again.
2.times do
  prev_verbose = $VERBOSE
  $VERBOSE = nil
  begin
    load SCRIPT
  ensure
    $VERBOSE = prev_verbose
  end

  result = begin
    Graphics.delta
  rescue SystemStackError
    :stack_overflow
  end
  assert_eq(result, 1.0, 'a prepended Graphics.delta gives seconds')
end

test_passed('test_pokemon_delta_compat', 2)
