#!/usr/bin/env ruby
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Unit tests for the const_get rule of the const_missing hook in
# platform_compat.rb. A missing constant that a script asks for by
# name raises NameError, as on Windows, because games rescue it to
# read optional settings. The miaowm5 scripts of BLACK SOULS II read
# `config.const_get(key) rescue nil`, then add 200 to the window z.
# The stub made the z a Class, and each battle start failed.
# Run: ruby mkxp-z-apple-mobile/tools/test_const_get.rb

require_relative 'assertion_count'

ROOT = File.expand_path('..', __dir__)

def assert_eq(actual, expected, label)
  asserted
  return if actual == expected

  warn "FAIL: #{label}\n  expected: #{expected.inspect}\n  actual:   #{actual.inspect}"
  exit 1
end

def name_error_of
  yield
  :no_error
rescue NameError
  :name_error
end

prev_verbose = $VERBOSE
$VERBOSE = nil
begin
  load File.join(ROOT, 'scripts', 'preload', 'platform_compat.rb')
ensure
  $VERBOSE = prev_verbose
end
$RGSS_SCRIPTS = []

module M5Round20141210
  X = nil
  SWI = 1
end

config = {}
# rubocop:disable Style/RescueModifier -- the game script reads its settings this way
%i[X Z SWI INV_SWI].each { |key| config[key] = (M5Round20141210.const_get(key) rescue nil) }
# rubocop:enable Style/RescueModifier
config[:Z] ||= 0
config[:Z] += 200
assert_eq(config, { :X => nil, :Z => 200, :SWI => 1, :INV_SWI => nil },
          'the miaowm5 settings probe gets nil for a missing setting')

assert_eq(name_error_of { M5Round20141210.const_get('Z') }, :name_error,
          'a String name raises NameError')
string_like = Object.new
def string_like.to_str
  'Z'
end
assert_eq(name_error_of { M5Round20141210.const_get(string_like) }, :name_error,
          'a name that converts with to_str raises NameError')
assert_eq(name_error_of { M5Round20141210.const_get(:Z, false) }, :name_error,
          'the form that skips the ancestors raises NameError')
assert_eq(name_error_of { Object.const_get(:MissingWin32Library) }, :name_error,
          'a missing top-level constant raises NameError')
assert_eq(name_error_of { Object.const_get('M5Round20141210::Z') }, :name_error,
          'a missing constant in a path raises NameError')
assert_eq(name_error_of { M5Round20141210.const_get(:MissingDownloadError) }, :name_error,
          'a missing Error name raises NameError and makes no error class')
assert_eq(M5Round20141210.const_defined?(:MissingDownloadError), false,
          'the probe of an Error name defines nothing')
assert_eq(M5Round20141210.const_get(:SWI), 1, 'a defined constant still resolves')
assert_eq(IOS::NullStub.const_get(:System), IOS::NullStub,
          'a constant of a missing library is still the stub')

# The library stubs that the hook exists for still work, also right
# after a probe raised.
module Berka; end
assert_eq(FmodEx::System, IOS::NullStub, 'a missing library and its members are the stub')
assert_eq(M5Round20141210::Z, IOS::NullStub, 'a missing constant in code is the stub')
assert_eq(Berka::NetErrorErr.ancestors.include?(StandardError), true,
          'a missing Error name in code is an error class')

# A game const_missing runs inside the const_get call that asks for
# the name. A library that it names in code is still the stub.
module LazyLibrary
  def self.const_missing(_name)
    ::FmodEx::System
  end
end
assert_eq(LazyLibrary.const_get(:Loaded), IOS::NullStub,
          'a library in code inside a game const_missing is the stub')
assert_eq(LazyLibrary.const_get(:FmodEx), IOS::NullStub,
          'a library in code that has the name the call asks for is the stub')
assert_eq(LazyLibrary.const_get('Loaded::FmodEx'), IOS::NullStub,
          'a path through a game const_missing is the stub')

# A game const_missing can return a module and define no constant.
module SettingsLoader
  def self.const_missing(_name)
    Module.new { const_set(:SWI, 1) }
  end
end
assert_eq(SettingsLoader.const_get('DynamicConfig::SWI'), 1,
          'a setting of a module from a game const_missing resolves')
assert_eq(name_error_of { SettingsLoader.const_get('DynamicConfig::Z') }, :name_error,
          'a missing setting of a module from a game const_missing raises NameError')

# The engine names each section "NNN:Name" when it evals it, and the
# error alert names the script of the first backtrace frame.
$RGSS_SCRIPTS = [
  [0, 'Skipped', '', "class SkippedWrapper\nend\nmodule KnownNamespace\nend\nZ = 0\n"],
  [0, 'Caller', '', ''],
  [0, 'Later', '', "class LaterScene\nend\n"]
]

def run_section(index, code)
  # rubocop:disable Security/Eval -- the engine evals each section the same way
  eval(code, TOPLEVEL_BINDING, "#{index.to_s.rjust(3, '0')}:#{$RGSS_SCRIPTS[index][1]}", 1)
  # rubocop:enable Security/Eval
end

assert_eq(run_section(1, 'Object.const_get(:SkippedWrapper)'), IOS::NullStub,
          'a class from a section that already ran and failed stays a stub')
assert_eq(run_section(1, 'begin; Object.const_get(:LaterScene); rescue NameError; :missing; end'), :missing,
          'a class from a later section raises NameError')
assert_eq(run_section(1, 'M5Round20141210.const_get(:Z) rescue nil'), nil,
          'a setting that a section assigns at column 0 still raises NameError')
frame = run_section(1, "begin\n  M5Round20141210.const_get(:Z)\nrescue NameError => e\n  e.backtrace[0]\nend")
assert_eq(frame[0, 11], '001:Caller:', 'the first frame of the error is the game script')
frame = run_section(1, "begin\n  Object.const_get('bad name')\nrescue NameError => e\n  e.backtrace[0]\nend")
assert_eq(frame[0, 11], '001:Caller:', 'the first frame of a bad name error is the game script')
no_ancestors = 'begin; M5Round20141210.const_get(:SkippedWrapper, false); rescue NameError; :missing; end'
assert_eq(run_section(1, no_ancestors), :missing,
          'a top-level class does not resolve inside a module without the ancestors')
assert_eq(run_section(1, no_ancestors.sub('false', 'nil')), :missing,
          'a nil inherit argument skips the ancestors, as false does')
assert_eq(run_section(1, 'Object.const_get(:SkippedWrapper, false)'), IOS::NullStub,
          'a class from a failed section stays a stub in Object without the ancestors')
assert_eq(run_section(1, "M5Round20141210.const_get('::SkippedWrapper')"), IOS::NullStub,
          'a class from a failed section stays a stub in a path that starts at the top')
module KnownNamespace; end
assert_eq(name_error_of { Object.const_get('KnownNamespace::KnownNamespace') }, :name_error,
          'a later part of a path that only shares the name of a game class raises NameError')
module PBItems; end
frame = run_section(1, "begin\n  PBItems::NOPE\nrescue NameError => e\n  e.backtrace[0]\nend")
assert_eq(frame[0, 11], '001:Caller:', 'the first frame of a PB* table miss is the game script')

test_passed('test_const_get', 29)
