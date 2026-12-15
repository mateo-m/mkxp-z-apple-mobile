#!/usr/bin/env ruby
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Tests for the INI file functions of kernel32 in win32_wrap.rb, which
# games use to keep settings such as the volume.
# Run: ruby mkxp-z-apple-mobile/tools/test_win32_ini.rb

require_relative 'save_fs_harness'

module Graphics
  def self.update; end
end

reset_workspace!
at_exit { FileUtils.rm_rf(WORK) }
Dir.chdir(GAME)
load_windows_fs!
System.define_singleton_method(:puts) { |*_args| nil }
System.define_singleton_method(:report_windows_function_missing) { |_name| nil }
load File.join(ROOT, 'scripts', 'preload', 'win32_wrap.rb')

def get_int(section, key, default, file = './Game.ini')
  Win32API.new('kernel32', 'GetPrivateProfileInt', 'ppip', 'i').call(section, key, default, file)
end

# Reads as the Fullscreen++ script of Zeus81 does.
def get_string(section, key, default, file = './Game.ini', size = 256)
  buffer = [].pack('x256')
  length = Win32API.new('kernel32', 'GetPrivateProfileString', 'ppppip', 'i')
                   .call(section, key, default, buffer, size, file)
  buffer[0, length]
end

def put(section, key, value, file = './Game.ini')
  Win32API.new('kernel32', 'WritePrivateProfileString', 'pppp', 'i').call(section, key, value, file)
end

def seed(text, name = 'Game.ini')
  File.binwrite(File.join(GAME, name), text)
end

def content(name = 'Game.ini')
  File.binread(File.join(GAME, name))
end

GAME_INI = "[Game]\r\nTitle=My Game\r\nLibrary=RGSS301.dll\r\n\r\n" \
           "[Volume]\r\n; loudness\r\nBGM = 80 \r\nSE=-5\r\nME=loud\r\nBGS=\r\nName=\"two words\"\r\n".b.freeze

# --- reads ---
assert_eq(get_int('Volume', 'BGM', 100), 100, 'a missing file gives the default number')
assert_eq(get_string('Volume', 'BGM', 'on'), 'on', 'a missing file gives the default text')
assert_eq(raw_entries(GAME) - %w[. ..], [], 'a read makes no file')

seed(GAME_INI)
assert_eq(get_int('Sound', 'BGM', 100), 100, 'a missing section gives the default')
assert_eq(get_int('Volume', 'Voice', 100), 100, 'a missing key gives the default')
assert_eq(get_int('Game', 'BGM', 100), 100, 'a key of another section gives the default')
assert_eq(get_int('Volume', 'BGM', 100), 80, 'a number')
assert_eq(get_int('VOLUME', 'bgm', 100), 80, 'section and key match in another case')
assert_eq(get_int('Volume', 'SE', 100), -5, 'a negative number')
assert_eq(get_int('Volume', 'ME', 100), 0, 'text that is not a number gives 0')
seed("[Keys]\r\nUp=0x1E\r\n")
assert_eq(get_int('Keys', 'Up', 0), 30, 'a hexadecimal number')
seed(GAME_INI)
assert_eq(get_int('Volume', 'BGS', 100), 100, 'an empty value gives the default number')
assert_eq(get_string('Volume', 'BGS', 'on'), '', 'an empty value is empty text')
assert_eq(get_string('Game', 'Title', ''), 'My Game', 'a text')
assert_eq(get_string('Volume', 'BGM', ''), '80', 'spaces around a value are not part of it')
assert_eq(get_string('Volume', 'Name', ''), 'two words', 'quotes around a value are not part of it')
assert_eq(get_string('Game', 'Title', '', '.\\Game.ini'), 'My Game', 'a path with a backslash')
assert_eq(get_string('Game', 'Title', '', "#{Dir.pwd}/Game.ini"), 'My Game', 'a full path')
assert_eq(get_string('Game', 'Title', '', './Game.ini', 3), 'My', 'a small buffer gets the start and a null')
assert_eq(get_string('Game', 'Nope', nil), '', 'no default text is empty text')
assert_eq(get_string('Game', 'Nope', "on\0off"), 'on', 'the default text ends at its first null')
assert_eq(
  Win32API.new('kernel32', 'GetPrivateProfileString', 'ppppip', 'i').call('Game', 'Title', '', nil, 0, './Game.ini'),
  0,
  'no buffer gets nothing'
)

seed("[A]\r\nx=1\r\n[A]\r\ny=2\r\n")
assert_eq(get_int('A', 'y', 7), 7, 'a second section with the same name is not read')
assert_eq(get_string('A', 'z', 'on  '), 'on', 'spaces at the end of the default text are cut')
assert_eq(get_string('A', 'z', 0), '', 'the integer 0 as the default is a null pointer')
short = 'xxxx'.dup
Win32API.new('kernel32', 'GetPrivateProfileString', '', '').call('A', 'z', 'abcdef', short, 256, './Game.ini')
assert_eq(short, "abc\0", 'a size above the real buffer still leaves a null at the end')

seed("[Game]\r\nTitle=Pok\xE9mon\r\n".b)
title = "\0" * 16
Win32API.new('kernel32', 'GetPrivateProfileString', '', '').call('Game', 'Title', '', title, 16, './Game.ini')
assert_eq(title.delete("\0"), "Pok\xE9mon".b, 'a script can edit a value that is not UTF-8')
seed(GAME_INI)

# --- writes ---
assert_eq(put('Volume', 'bgm', '30'), 1, 'a write reports success')
assert_eq(content, GAME_INI.sub('BGM = 80 ', 'bgm=30'), 'a write changes only the line of the key')
assert_eq(get_int('Volume', 'BGM', 100), 30, 'the new value stays')

seed(GAME_INI)
put('Game', 'Fullscreen', '1')
assert_eq(
  content,
  GAME_INI.sub("RGSS301.dll\r\n", "RGSS301.dll\r\nFullscreen=1\r\n"),
  'a new key goes to the end of its section'
)

seed("[Game]\nTitle=A")
put('Volume', 'BGM', '30')
assert_eq(content, "[Game]\nTitle=A\r\n[Volume]\r\nBGM=30\r\n", 'a new section goes to the end of the file')

assert_eq(put('User', 'id', 'x', './User.ini'), 1, 'a write makes the file that the game names')
assert_eq(content('User.ini'), "[User]\r\nid=x\r\n", 'the new file')

# The host Ruby wrapper takes UTF-8 text, and the file can hold Shift_JIS.
sjis = "[Game]\r\nTitle=\x83\x5C\r\n".b
seed(sjis)
put('Game', 'Name', 'ポ')
assert_eq(content, sjis + "Name=ポ\r\n".b, 'a write keeps bytes of another encoding')

seed(GAME_INI)
[[nil, 'BGM', '1'], ['Volume', nil, '1'], ['Volume', 'BGM', nil]].each do |section, key, value|
  assert_eq(put(section, key, value), 0, 'a write with a null argument fails')
end
assert_eq(content, GAME_INI, 'a write that fails keeps the file')

# The script text of a game that targets Ruby 1.8 is binary.
assert_eq(put('Volume', 'BGM', '30', './Réglages.ini'.b), 1, 'a write to a file name in raw bytes')
assert_eq(get_int('Volume', 'BGM', 100, './Réglages.ini'), 30, 'the file has the same name in UTF-8')

# --- the file stays in the folders of the game ---
outside = File.join(WORK, 'Outside.ini')
File.binwrite(outside, GAME_INI)
['../Outside.ini', outside].each do |path|
  assert_eq(get_string('Game', 'Title', 'none', path), 'none', 'a file outside the game gives the default')
  assert_eq(put('Game', 'Title', 'x', path), 0, 'a write outside the game fails')
end
assert_eq(File.binread(outside), GAME_INI, 'the file outside the game stays')
assert_eq(put('A', 'b', 'c', "#{USERDATA}/Settings.ini"), 1, 'a write in the save folder of the game')
assert_eq(put('A', 'b', 'c', './Missing/Settings.ini'), 0, 'a write in a missing folder fails')
assert_eq(get_int('A', 'b', 7, nil), 7, 'no file name gives the default')
assert_eq(put('A', 'b', 'c', nil), 0, 'a write with no file name fails')

# --- the name of the file on the disk ---
File.rename(File.join(GAME, 'Game.ini'), File.join(GAME, 'GAME.INI'))
with_engine_fs(FakeEngineFS.new(nil)) do
  with_recorded_raw_paths do |records|
    put('Volume', 'BGM', '30')
    assert_eq(records.last, File.join(GAME, 'GAME.INI'), 'a write goes to the name that the file has on the disk')
  end
end

%w[GetPrivateProfileIntA GetPrivateProfileStringA WritePrivateProfileStringA].each do |name|
  assert_true(Win32API.new('kernel32', name, '', '').instance_variable_defined?(:@mkxp_wrap_impl), name)
end

test_passed('test_win32_ini', 54)
