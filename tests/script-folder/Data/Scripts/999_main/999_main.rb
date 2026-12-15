# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Script-folder suite. A game whose one Scripts.rxdata section evals
# the files of Data/Scripts must still get the engine postloads after
# its classes exist and before this last file runs the game.

$script_folder_order << '999_main/999_main.rb'

EngineTest.suite('script-folder', 9)

# Ruby 1.8 and 1.9 have no parser API, so the split takes only the .rb
# files there.
parser = defined?(RubyVM::AbstractSyntaxTree)

EngineTest.test('the postloads see the classes of Data/Scripts') do
  EngineTest.assert(Game.respond_to?(:msgbox),
                    'Game.msgbox is missing, so rgss_plugin_stubs ran before Game existed')
end

EngineTest.test('only the files that the loader takes run, in its order') do
  files = ['001_first.rb', '002_game.rb', '001_folder/001_late.rb']
  files << '001_folder/002_fix.txt' if parser
  EngineTest.assert_equal(files + ['999_main/999_main.rb'], $script_folder_order, 'order')
end

EngineTest.test('a .txt file replaces a method of an earlier .rb file') do
  EngineTest.assert_equal(parser ? 'txt' : 'rb', script_folder_message, 'script_folder_message')
end

EngineTest.test('the definitions of the loader section stay') do
  EngineTest.assert(respond_to?(:script_folder_loader_ready?, true),
                    'script_folder_loader_ready? is missing')
end

EngineTest.test('$RGSS_SCRIPTS keeps the packed sections') do
  names = $RGSS_SCRIPTS.map { |section| section[1] }
  EngineTest.assert_equal(%w[harness Main], names, 'section names')
end

EngineTest.test('a top-level proc sets an instance variable that a later file reads') do
  $script_folder_on_map.call(5)
  EngineTest.assert_equal(5, @script_folder_map, '@script_folder_map')
end

# RPG Maker XP runs its scripts with nil as self.
EngineTest.test('self is nil where nil takes instance variables') do
  EngineTest.assert_equal(!nil.frozen?, nil?, 'self.nil?')
end

EngineTest.test('a top-level method is callable from each object, nil too') do
  [nil, 5, 'text', Object.new, Game].each do |object|
    result = object.instance_eval { script_folder_message }
    EngineTest.assert_equal(script_folder_message, result, object.inspect)
  end
end

EngineTest.test('a top-level call of using reaches the method of the game') do
  window = ['open']
  EngineTest.assert_equal('answer', script_folder_prompt(window), 'block result')
  EngineTest.assert_equal([], window, 'the window after the block')
end

EngineTest.finish
exit
