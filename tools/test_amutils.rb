#!/usr/bin/env ruby
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Tests the AmUtils.dll stand-in in win32_wrap.rb with small Windows
# program files that this file builds.
# Run: ruby tools/test_amutils.rb

require_relative 'assertion_count'
require 'tmpdir'
require 'fileutils'

ROOT = File.expand_path('..', __dir__)

def assert_eq(actual, expected, label)
  asserted
  return if actual == expected

  warn "FAIL: #{label}\n  expected: #{expected.inspect}\n  actual:   #{actual.inspect}"
  exit 1
end

Object.const_set(:System, Module.new do
  module_function

  define_method(:puts) { |*_args| nil }
end)

module Graphics
  def self.update; end
end

prev_verbose = $VERBOSE
$VERBOSE = nil
load File.join(ROOT, 'scripts', 'preload', 'win32_wrap.rb')
$VERBOSE = prev_verbose

IMAGE_BASE = 0x10000000
SECTION_RVA = 0x1000
SECTION_FILE_OFFSET = 0x200

def build_pe(section, resources = nil)
  directories = "\0" * 128
  directories[16, 8] = [SECTION_RVA, resources].pack('VV') if resources
  header = "MZ#{"\0" * 0x3A}#{[0x40].pack('V')}PE\0\0".b
  header << [0x14C, 1, 0, 0, 0, 224, 0x2102].pack('vvVVVvv')
  header << [0x10B].pack('v') << ("\0" * 26) << [IMAGE_BASE].pack('V') << ("\0" * 64) << directories
  header << ['.data', section.length, SECTION_RVA, section.length, SECTION_FILE_OFFSET].pack('a8VVVVx16')
  header.ljust(SECTION_FILE_OFFSET, "\0") + section
end

def directory(name, target)
  [0, 0, 0, 0, 0, 1, name, target].pack('VVvvvvVV')
end

def resource_block(offset, rva, size)
  directory(1, 0x80000000 | (offset + 24)) + directory(1033, offset + 48) + [rva, size, 0, 0].pack('VVVV')
end

def pad4(bytes)
  bytes.ljust((bytes.length + 3) / 4 * 4, "\0")
end

# A resource tree of [type, bytes] entries, each with one name and one
# language, as a section that starts with the tree. Each entry has a
# name directory, a language directory, and a data entry, in 64 bytes.
def build_resources(entries)
  tree = [0, 0, 0, 0, 0, entries.length].pack('VVvvvv')
  blocks = ''.b
  blobs = ''.b
  data = 16 + (entries.length * 72)
  entries.each_with_index do |(type, bytes), index|
    block = 16 + (entries.length * 8) + (index * 64)
    tree << [type, 0x80000000 | block].pack('VV')
    blocks << resource_block(block, SECTION_RVA + data + blobs.length, bytes.length)
    blobs << pad4(bytes)
  end
  tree + blocks + blobs
end

def utf16(text)
  "#{text}\0".unpack('U*').pack('v*')
end

def version_info(internal_name)
  key = utf16('InternalName')
  value = utf16(internal_name)
  [6 + key.length + value.length, value.length / 2, 1].pack('vvv') + key + value
end

def program(internal_name, embedded = [])
  entries = [[16, version_info(internal_name)]] + embedded.map { |bytes| [10, bytes] }
  section = build_resources(entries)
  build_pe(section, section.length)
end

def amutils(name)
  code = [0xBE, IMAGE_BASE + SECTION_RVA + 16, 0xB9, name.length + 1].pack('CVCV') + "\xF3\xA6".b
  section = "#{code}#{"\0" * (16 - code.length)}#{name}\0"
  build_pe(section)
end

def security_code(files)
  Dir.mktmpdir('test_amutils') do |folder|
    files.each { |name, bytes| File.binwrite(File.join(folder, name), bytes) }
    Dir.chdir(folder) { Win32API.new('AmUtils', 'GetSecurityCode', ['V'], 'I').call }
  end
end

EXPECTED = 'AV1BB12152006RRGGS'.b
player = program(EXPECTED)
# The check reads the smallest program file first. A broken file next
# to this one is read before it.
large_player = player + ("\0" * 65_536)

assert_eq(
  security_code('AmUtils.dll' => amutils(EXPECTED), 'Aveyond.exe' => program('Aveyond', [player])),
  1,
  'a launcher that holds the expected player passes'
)
assert_eq(
  security_code('AmUtils.dll' => amutils(EXPECTED), 'Game.exe' => player),
  1,
  'the expected player in the game folder passes'
)
assert_eq(
  security_code('amutils.DLL' => amutils(EXPECTED), 'aveyond.EXE' => program('Aveyond', [player])),
  1,
  'file names in another case pass'
)
assert_eq(
  security_code('AmUtils.dll' => amutils(EXPECTED), 'Aveyond.exe' => program('Aveyond', [program('Other')])),
  0,
  'a launcher that holds another player fails'
)
assert_eq(
  security_code('AmUtils.dll' => amutils(EXPECTED), 'Game.exe' => program('Game')),
  0,
  'a player with another name fails'
)
assert_eq(
  security_code('AmUtils.dll' => amutils(EXPECTED)),
  0,
  'a game folder with no program fails'
)
assert_eq(security_code('Game.exe' => player), 0, 'a game folder with no AmUtils.dll fails')
assert_eq(
  security_code('AmUtils.dll' => amutils(EXPECTED), 'Broken.exe' => "MZ#{"\xFF" * 99}".b, 'A.exe' => large_player),
  1,
  'a broken program file does not stop the check'
)
assert_eq(
  security_code(
    'AmUtils.dll' => amutils(EXPECTED), 'A.exe' => program('Aveyond', [player])[0, 680], 'B.exe' => large_player
  ),
  1,
  'a program file that ends inside its resources does not stop the check'
)
assert_eq(
  security_code('AmUtils.dll' => 'MZ'.b, 'Game.exe' => player),
  0,
  'a broken AmUtils.dll fails'
)

looping = [0, 0, 0, 0, 0, 80].pack('VVvvvv') + ([10, 0x80000000].pack('VV') * 80)
assert_eq(
  security_code('AmUtils.dll' => amutils(EXPECTED), 'A.exe' => build_pe(looping, looping.length), 'B.exe' => large_player),
  1,
  'a resource tree that points back at itself does not stop the check'
)

Dir.mktmpdir('test_amutils') do |folder|
  File.binwrite(File.join(folder, 'AmUtils.dll'), amutils(EXPECTED))
  File.binwrite(File.join(folder, 'A.exe'), player)
  File.chmod(0, File.join(folder, 'A.exe'))
  File.binwrite(File.join(folder, 'B.exe'), large_player)
  code = Dir.chdir(folder) { Win32API.new('AmUtils', 'GetSecurityCode', ['V'], 'I').call }
  assert_eq(code, 1, 'a program file that cannot be read does not stop the check')
end

test_passed('test_amutils', 12)
