#!/usr/bin/env ruby
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Unit tests for pokemon_input.rb in a game that prepends its own
# Input.update and calls super.
# Run: ruby tools/test_pokemon_input_prepend.rb

require_relative 'assertion_count'

SCRIPT = File.expand_path('../scripts/postload/pokemon_input.rb', __dir__)

def assert_eq(actual, expected, label)
  asserted
  return if actual == expected

  warn "FAIL: #{label}\n  expected: #{expected.inspect}\n  actual:   #{actual.inspect}"
  exit 1
end

$PokemonSystem = Object.new
$calls = []

module Input
  def self.update
    $calls << :engine
  end

  def self.jupdate; end

  def self.delta
    0
  end
end

# The second pass is an RGSS reset. It runs the game's scripts and the
# postload again, so the game prepends a new module.
2.times do
  game_update = Module.new do
    def update
      $calls << :game
      super
    end
  end
  Input.singleton_class.send(:prepend, game_update)

  prev_verbose = $VERBOSE
  $VERBOSE = nil
  begin
    load SCRIPT
  ensure
    $VERBOSE = prev_verbose
  end

  $calls.clear
  begin
    Input.update
  rescue SystemStackError
    $calls.replace([:stack_overflow])
  end
  assert_eq($calls, [:game, :engine], 'a prepended Input.update reaches the engine update one time')
end

test_passed('test_pokemon_input_prepend', 2)
