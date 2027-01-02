#!/usr/bin/env ruby
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Unit tests for the game-constant rule of the const_missing hook in
# platform_compat.rb. A constant that a later script section declares
# raises NameError, as on Windows, because games rescue it and take a
# fallback. Pokemon GS Vitro calls its language scene from section
# 202, the scene class is in section 215, and the stub made the
# chosen language a Class.
# Run: ruby mkxp-z-apple-mobile/tools/test_game_constants.rb

require_relative 'assertion_count'

ROOT = File.expand_path('..', __dir__)

def assert_eq(actual, expected, label)
  asserted
  return if actual == expected

  warn "FAIL: #{label}\n  expected: #{expected.inspect}\n  actual:   #{actual.inspect}"
  exit 1
end

prev_verbose = $VERBOSE
$VERBOSE = nil
begin
  load File.join(ROOT, 'scripts', 'preload', 'platform_compat.rb')
ensure
  $VERBOSE = prev_verbose
end

# The engine fills [3] with the decoded source and names each section
# "NNN:Name" when it evals it.
$RGSS_SCRIPTS = [
  [0, 'Skipped', '', "class SkippedWrapper\n  def self.ok; end\nend\n"],
  [0, 'PSystem_System', '', "LANGUAGES = []\n"],
  [0, 'Idioma Selector', '', "class LanguageScene < Object\nend\nSCENE_LIMIT = 4\n"],
  [0, 'Nested', '', "module Outer\n  class IndentedOnly\n  end\nend\n"]
]

def run_section(index, code)
  # rubocop:disable Security/Eval -- the engine evals each section the same way
  eval(code, TOPLEVEL_BINDING, "#{index.to_s.rjust(3, '0')}:#{$RGSS_SCRIPTS[index][1]}", 1)
  # rubocop:enable Security/Eval
end

language_section = <<-RUBY
  def choose_language
    LanguageScene.new.pick
  rescue StandardError
    :fallback
  end
  choose_language
RUBY
assert_eq(run_section(1, language_section), :fallback,
          'a class from a later section raises NameError, so the game falls back')

assert_eq(run_section(1, 'begin; SCENE_LIMIT; rescue NameError; :missing; end'), :missing,
          'a constant assigned in a later section raises NameError')

assert_eq(run_section(1, 'SkippedWrapper'), IOS::NullStub,
          'a class from a section that already ran and failed stays a stub')

assert_eq(run_section(1, 'IndentedOnly'), IOS::NullStub,
          'an indented declaration is not a top-level game constant')

assert_eq(run_section(1, 'NotInTheGame'), IOS::NullStub,
          'a name the game never declares stays a stub')

assert_eq(run_section(3, 'LanguageScene'), IOS::NullStub,
          'once the declaring section ran, a missing class is a stub again')

# The skill-name script of King Exit looks for a side-view battle
# script like this. The stub answered yes, so the script called
# methods of the missing one and each attack ended the game.
probe_section = <<-RUBY
  def sideview?
    begin
      N03::ACTOR_POSITION
      return true
    rescue
      return false
    end
  end
RUBY
battle_scene = "class BattleScene\n  ACTORS = 4\nend\n"
nested_probe = "begin\n  BattleScene::ENEMIES\n  :found\nrescue NameError\n  :missing\nend\n"
$RGSS_SCRIPTS = [[0, 'Top:Skill', '', probe_section],
                 [0, 'Battle', '', battle_scene],
                 [0, 'Nested', '', nested_probe],
                 [0, 'Modifier', '', "N03 rescue :missing # optional\n"],
                 [0, 'Value', '', "position = N03::ACTOR_POSITION\n"],
                 [0, 'Failed', '', "  module Fmod\n  end\n"],
                 [0, 'Declared', '', "Fmod\n"],
                 [0, "\x82\x65", '', "N03 rescue :missing\n"]]
run_section(0, probe_section)
assert_eq(sideview?, false, 'a statement that is only an undeclared constant raises NameError')
run_section(1, battle_scene)
assert_eq(run_section(2, nested_probe), :missing,
          'an undeclared constant of a game class raises NameError')
assert_eq(run_section(3, $RGSS_SCRIPTS[3][3]), :missing, 'a rescue modifier gets the NameError')
assert_eq(run_section(4, $RGSS_SCRIPTS[4][3]), IOS::NullStub,
          'a constant that the script uses stays a stub')
assert_eq(run_section(6, $RGSS_SCRIPTS[6][3]), IOS::NullStub,
          'a constant from a section that failed stays a stub')
assert_eq(run_section(7, $RGSS_SCRIPTS[7][3]), :missing, 'a Shift JIS section name does not break the lookup')

# Values that a script uses, on a line of their own.
values = ["position =\n  N03::ACTOR_POSITION\n", "[1,\n # the add-on\n N03::ACTOR_POSITION\n].last\n",
          "def add_on_position\n  N03::ACTOR_POSITION\n\nend\nadd_on_position\n",
          "if true\n  N03::ACTOR_POSITION\nelse\n  1\nend\n",
          "if\n  N03::ACTOR_POSITION\n  IOS::NullStub\nend\n",
          "begin\n  N03::ACTOR_POSITION\nrescue LoadError\n  1\nend\n"]
$RGSS_SCRIPTS = values.map { |code| [0, 'Values', '', code] }
values.each_with_index do |code, index|
  assert_eq(run_section(index, code), IOS::NullStub, "a value on its own line stays a stub: #{code.inspect}")
end

# MeLT reads the reserve size of an optional party script and
# subtracts it. The stub made `4 - stub` raise "coerce must return
# [x, y]" when the menu opened.
melt = "back_number = (Game_Party::BACKWARD_MEMBERS rescue 0)\n4 - back_number\n"
used = "back_number = Game_Party::BACKWARD_MEMBERS\n"
$RGSS_SCRIPTS = [[0, 'MeLT', '', melt], [0, 'Used', '', used]]
class Game_Party; end
assert_eq(run_section(0, melt), 4, 'a constant before a rescue modifier raises NameError')
assert_eq(run_section(1, used), IOS::NullStub, 'a constant without a rescue modifier stays a stub')
declared = "(Game_Party::BACKWARD_MEMBERS rescue 0)\n"
$RGSS_SCRIPTS = [[0, 'Declared', '', declared], [0, 'Party', '', "  BACKWARD_MEMBERS = 2\n"]]
assert_eq(run_section(0, declared), IOS::NullStub,
          'a rescued constant that a section declares stays a stub')

later = 'begin; SjisScene; rescue NameError; :missing; end'
$RGSS_SCRIPTS = [[0, "\x82\x65", '', later], [0, 'Scene', '', "class SjisScene\nend\n"]]
assert_eq(run_section(0, later), :missing,
          'a Shift JIS section name does not break the check of the running section')

$RGSS_SCRIPTS = [[0, 'Other game', '', "class Unrelated\nend\n"],
                 [0, 'Idioma Selector', '', "class LanguageScene\nend\n"]]
assert_eq(run_section(0, 'begin; LanguageScene; rescue NameError; :missing; end'), :missing,
          'a new script list is read again')

test_passed('test_game_constants', 23)
