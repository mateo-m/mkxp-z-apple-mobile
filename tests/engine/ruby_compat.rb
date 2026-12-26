# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Interpreter compatibility suite.
#
# The engine ships Ruby 1.8, 1.9 and 3.1, and a launcher picks one
# per game. A game that runs on one must run on the others, so every
# check here states a behaviour that has to be the same on all three.
#
# Run it on each interpreter:
#
#   tools/run-engine-tests.sh --suite ruby_compat.rb --ruby 18
#   tools/run-engine-tests.sh --suite ruby_compat.rb --ruby 19
#   tools/run-engine-tests.sh --suite ruby_compat.rb --ruby 31
#
# This file must parse on all three.

unless defined?(EngineTest)
  harness_path = File.join(File.dirname(__FILE__), 'harness.rb')
  eval(File.read(harness_path), TOPLEVEL_BINDING, harness_path) # rubocop:disable Security/Eval
end

EngineTest.suite('ruby-compat', 22)

# A path with no per-cent sign in it, and a spare argument after it.
# Pokemon Essentials writes many calls in this shape.
SPARE = 'Graphics/Pictures/Logros/img/3c.png'.freeze

def with_debug
  $DEBUG = true
  yield
ensure
  $DEBUG = false
end

EngineTest.test('$DEBUG keeps what a game writes') do
  with_debug do
    EngineTest.assert_equal(true, $DEBUG, '$DEBUG after a game turns it on')
  end
  EngineTest.assert_equal(false, $DEBUG, '$DEBUG after a game turns it off')
end

EngineTest.test('$-d follows $DEBUG') do
  with_debug do
    EngineTest.assert_equal(true, $-d, '$-d')
  end
end

EngineTest.test('sprintf drops a spare argument while $DEBUG is on') do
  with_debug do
    # rubocop:disable Style/FormatString -- the three entry points into
    # rb_str_format are the subject, so each check names its own.
    EngineTest.assert_equal(SPARE, sprintf(SPARE, 3), 'sprintf')
    # rubocop:enable Style/FormatString
  end
end

EngineTest.test('format drops a spare argument while $DEBUG is on') do
  with_debug do
    EngineTest.assert_equal(SPARE, format(SPARE, 3), 'format')
  end
end

EngineTest.test('String#% drops a spare argument while $DEBUG is on') do
  with_debug do
    # rubocop:disable Style/FormatString -- see the sprintf check above.
    EngineTest.assert_equal(SPARE, SPARE % [3], 'String#%')
    # rubocop:enable Style/FormatString
  end
end

EngineTest.test('sprintf still fills the directives it has') do
  with_debug do
    # rubocop:disable Style/FormatString, Style/RedundantFormat, Style/FormatStringToken
    # The literal result is the point: the call must still read its
    # directives, and plain tokens are what a game writes.
    EngineTest.assert_equal('a 2', sprintf('%s %d', 'a', 2), 'sprintf with directives')
    # rubocop:enable Style/FormatString, Style/RedundantFormat, Style/FormatStringToken
  end
end

# The engine loads RPG Maker's built-in classes from
# scripts/preload/rpg_*.rb. A file that fails to load only logs.
EngineTest.test('the RPG module of the game loads') do
  EngineTest.assert_equal(true, RPG.const_defined?(:Map), 'RPG::Map')
end

# tests/host/host.m names the launcher and passes no version.
EngineTest.test('$userAgent is the name of the launcher') do
  EngineTest.assert_equal('mkxp-z engine tests', $userAgent, '$userAgent')
end

EngineTest.test('$userAgentVersion is a frozen "unknown" when the launcher passes no version') do
  EngineTest.assert_equal('unknown', $userAgentVersion, '$userAgentVersion')
  EngineTest.assert_equal(true, $userAgentVersion.frozen?, '$userAgentVersion.frozen?')
end

EngineTest.load_preloads(%w[windows_fs platform_compat])

# LonaRPG's light script runs @sprite.visible = @sprite, and Galv's
# Event Pop Ups in Hello Charlotte EP1 runs font.shadow = 20. The
# test host runs as RGSS1, where Font has no shadow, so bold stands in.
EngineTest.test('a flag setter takes any value as true, and nil as false') do
  sprite = Sprite.new
  begin
    sprite.visible = sprite
    EngineTest.assert_equal(true, sprite.visible, 'visible after a Sprite')
    sprite.visible = nil
    EngineTest.assert_equal(false, sprite.visible, 'visible after nil')
  ensure
    sprite.dispose
  end
  font = Font.new
  font.bold = 20
  EngineTest.assert_equal(true, font.bold, 'bold after 20')
end

# BLACK SOULS II reads optional settings with `const_get(key) rescue
# nil`. RPG Maker on Windows raises NameError for a missing one.
module EngineTestSettings
  SWI = 1
end

EngineTest.test('const_get of a missing constant raises NameError, and code still gets the stub') do
  # rubocop:disable Style/RescueModifier -- the game script reads its settings this way
  EngineTest.assert_equal(nil, (EngineTestSettings.const_get(:MISSING_Z) rescue nil), 'const_get(:MISSING_Z)')
  # rubocop:enable Style/RescueModifier
  EngineTest.assert_equal(1, EngineTestSettings.const_get(:SWI), 'const_get(:SWI)')
  EngineTest.assert_equal(IOS::NullStub, EngineTestSettings::MISSING_Z, 'EngineTestSettings::MISSING_Z')
end

# King Exit looks for an optional battle script this way, and takes a
# stub as proof that the player has it.
EngineTest.test('a script that only names a constant finds out that it is missing') do
  scripts = $RGSS_SCRIPTS
  code = "begin\n  EngineTestAddOn::POSITION\n  :found\nrescue NameError\n  :missing\nend\n"
  begin
    $RGSS_SCRIPTS = [[0, 'Battle', '', code]]
    EngineTest.assert_equal(:missing, eval(code, TOPLEVEL_BINDING, '000:Battle'), 'the check') # rubocop:disable Security/Eval
  ensure
    $RGSS_SCRIPTS = scripts
  end
end

# The hook compares the section that declares a constant with the
# section that runs. The methods of an early section run for the whole
# game, so only the top level of the script tells which one that is.
def with_sections(*codes)
  scripts = $RGSS_SCRIPTS
  $RGSS_SCRIPTS = codes.map { |code| [0, 'Section', '', code] }
  yield
ensure
  $RGSS_SCRIPTS = scripts
end

EngineTest.test('a constant from a section that failed is a stub in the method of an earlier section') do
  scene = "def engine_test_scene\n  scene = EngineTestFailed\n  scene\nend\n"
  main = 'engine_test_scene'
  with_sections(scene, "class EngineTestFailed\nend\n", main) do
    eval(scene, TOPLEVEL_BINDING, '000:Section') # rubocop:disable Security/Eval
    result = eval(main, TOPLEVEL_BINDING, '002:Section') # rubocop:disable Security/Eval
    EngineTest.assert_equal(IOS::NullStub, result, 'the constant')
  end
end

EngineTest.test('a constant from a section that did not run yet raises NameError') do
  code = "begin\n  scene = EngineTestLater\n  scene\nrescue NameError\n  :missing\nend\n"
  with_sections(code, "class EngineTestLater\nend\n") do
    EngineTest.assert_equal(:missing, eval(code, TOPLEVEL_BINDING, '000:Section'), 'the constant') # rubocop:disable Security/Eval
  end
end

# On Ruby 1.8 the hook raises an error of its own to read the position.
EngineTest.test('a missing constant in a rescue clause does not raise the rescued error again') do
  code = "begin\n  raise LoadError, 'no dll'\nrescue LoadError\n  EngineTestFallback\nend\n"
  EngineTest.assert_equal(IOS::NullStub, eval(code, TOPLEVEL_BINDING, '000:Battle'), 'the constant') # rubocop:disable Security/Eval
end

# Essentials writes $game_variables with Marshal.dump. A missing
# constant turns into IOS::NullStub, and a variable can hold it.
EngineTest.test('a save that holds the null stub dumps and loads') do
  loaded = Marshal.load(Marshal.dump([1, IOS::NullStub]))
  EngineTest.assert_equal([1, IOS::NullStub], loaded, 'loaded values')
end

EngineTest.test('a failed Marshal.dump still raises and logs the value') do
  $marshal_trace_lines = []
  class << MKXPMarshalTrace
    alias_method :engine_test_log, :log
    alias_method :engine_test_logging?, :logging?
    def log(line)
      $marshal_trace_lines.push(line)
    end

    def logging?
      true
    end
  end
  begin
    raised = begin
      Marshal.dump([1, proc {}])
      nil
    rescue TypeError => e
      e
    end
  ensure
    class << MKXPMarshalTrace
      alias_method :log, :engine_test_log
      alias_method :logging?, :engine_test_logging?
    end
  end
  EngineTest.assert_equal(TypeError, raised.class, 'error class')
  EngineTest.assert_equal(true, $marshal_trace_lines[0].to_s.include?('Array[1] = a Proc'),
                          "log line: #{$marshal_trace_lines[0]}")
  EngineTest.assert_equal(true, [true, false].include?(System.debug_log?), 'System.debug_log? is a boolean')
end

# Each game with postloads on gets the nil stubs of scripts/postload. A
# stub must answer only a call that nil has no method for, so a game gets
# what RPG Maker gives for each call that nil answers.
NIL_METHODS = nil.methods.select { |name| nil.respond_to?(name) }
NIL_METHODS_BEFORE_STUBS = NIL_METHODS.map { |name| nil.method(name) }
NIL_CLASS_METHODS_BEFORE_STUBS = NilClass.instance_methods(false)
EngineTest.load_postloads(%w[nilclass_safe_stubs])

EngineTest.test('the nil stubs keep each method that nil has') do
  replaced = []
  NIL_METHODS.each_with_index do |name, index|
    replaced.push(name.to_s) unless nil.method(name) == NIL_METHODS_BEFORE_STUBS[index]
  end
  EngineTest.assert_equal([], replaced.sort, 'methods that a stub replaces')
end

# Victor Engine - Damage Popup (MusArchive: Chronosia) runs
# @damaged |= value while @damaged is still nil.
EngineTest.test('nil | false is false') do
  damaged = nil
  damaged |= false
  damaged |= false
  EngineTest.assert_equal(false, damaged, 'nil | false | false')
end

EngineTest.test('an inspect keeps a nil') do
  EngineTest.assert_equal('[1, nil]', [1, nil].inspect, '[1, nil].inspect')
end

# Pokemon Flux calls nil.id on Ruby 3.1, which has no Object#id.
EngineTest.test('nil.id is nil where nil has no id') do
  expected = NIL_METHODS.map(&:to_s).include?('id') ? nil.object_id : nil
  EngineTest.assert_equal(expected, nil.id, 'nil.id')
end

EngineTest.test('a nil stub answers a call that nil has no method for') do
  EngineTest.assert_equal('', nil.downcase, 'nil.downcase')
end

# The next suites of the same launch run in this Ruby, and the stubs
# change what they test: to_str turns Dir.chdir(nil) into Dir.chdir('').
(NilClass.instance_methods(false) - NIL_CLASS_METHODS_BEFORE_STUBS).each do |name|
  NilClass.send(:remove_method, name)
end

EngineTest.finish
exit
