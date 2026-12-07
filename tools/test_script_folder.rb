#!/usr/bin/env ruby
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Tests for script_folder_split.rb. The device suite in
# tests/script-folder runs the split inside the engine.
# Run: ruby mkxp-z-apple-mobile/tools/test_script_folder.rb

require 'fileutils'
require 'tmpdir'
require_relative 'assertion_count'
require_relative '../scripts/preload/script_folder_split'

def assert_eq(actual, expected, label)
  asserted
  return if actual == expected

  warn "FAIL: #{label}\n  expected: #{expected.inspect}\n  actual:   #{actual.inspect}"
  exit 1
end

# The loader of Pokémon Unbreakable Ties 4.9.1, which evals every file.
ALL_FILES_LOADER = <<~RUBY.freeze
  def load_scripts_from_folder(path)
    files   = []
    folders = []
    Dir.foreach(path) do |f|
      next if f == '.' || f == '..'
      (File.directory?(path + "/" + f)) ? folders.push(f) :  files.push(f)
    end
    files.sort!
    files.each do |f|
      code = File.open(path + "/" + f, "r") { |file| file.read }
      begin
        eval(code, nil, f)
      rescue ScriptError
        raise ScriptError.new($!.message)
      rescue
        $!.message.sub!($!.message, traceback_report)
        raise_traceback_error
      end
    end
    folders.sort!
    folders.each do |folder|
      load_scripts_from_folder(path + "/" + folder)
    end
  end

  def traceback_report
    $!.message
  end

  def raise_traceback_error
    raise
  end
RUBY

RUBY_FILES_LOADER = <<~RUBY.freeze
  def load_scripts_from_folder(path)
    files   = []
    folders = []
    Dir.foreach(path) do |f|
      next if ['.', '..'].include?(f)

      if File.directory?("\#{path}/\#{f}")
        folders.push(f) unless f =~ /^\\./
      elsif f =~ /\\.rb$/i
        files.push(f)
      end
    end
    files.sort.each do |f|
      eval(File.read("\#{path}/\#{f}"), nil, f)
    end
    folders.sort.each do |folder|
      load_scripts_from_folder("\#{path}/\#{folder}")
    end
  end
RUBY

CALL = "load_scripts_from_folder('Data/Scripts')\n".freeze

def write(path, code)
  FileUtils.mkdir_p(File.dirname(path))
  File.binwrite(path, code)
end

def section(name, code)
  [0, name, '', code]
end

def assert_order_and_shape
  FileUtils.rm_rf('Data/Scripts')
  write('Data/Scripts/002_b.rb', 'b')
  write('Data/Scripts/001_a.rb', 'a')
  write('Data/Scripts/001_folder/001_late.rb', 'late')
  write('Data/Scripts/999_main/999_main.rb', 'main')

  main = section('Main', "x = 1\n#{ALL_FILES_LOADER}#{CALL}")
  scripts = [section('Before', 'x'), main, section('After', 'y')]
  out = MKXPScriptFolder.expand(scripts, 1)

  assert_eq(out.map { |s| s[1] }, %w[Before Main 001_a.rb 002_b.rb 001_late.rb 999_main.rb After],
            'files by name, then subfolders by name, between the neighbours')
  assert_eq(out.map { |s| s[3] }.values_at(2, 3, 4, 5), %w[a b late main], 'each section holds its file')
  assert_eq(out[1][3], "x = 1\n#{ALL_FILES_LOADER}\n", 'the Main section keeps the definitions and loses the call')
  assert_eq(main[3], "x = 1\n#{ALL_FILES_LOADER}#{CALL}", 'the input section is not changed')
  assert_eq(scripts.length, 3, 'the input array is not changed')
end

# Unbreakable Ties fixes its message box in a .txt file that its
# loader evals after the .rb file it replaces.
def assert_text_file_runs_when_the_loader_takes_it
  FileUtils.rm_rf('Data/Scripts')
  write('Data/Scripts/001_Messages.rb', "def message_source\n  'rb'\nend\n")
  write('Data/Scripts/22_Others/Window name.txt', "def message_source\n  'txt'\nend\n")

  out = MKXPScriptFolder.expand([section('Main', "#{ALL_FILES_LOADER}#{CALL}")], 0)
  assert_eq(out.map { |s| s[1] }, ['Main', '001_Messages.rb', 'Window name.txt'], 'the .txt file is a section')

  game = Object.new
  out.drop(1).each { |s| game.instance_eval(s[3]) }
  assert_eq(game.message_source, 'txt', 'the .txt file replaces the method of the .rb file')
end

def assert_loader_ends_where_ruby_ends_it
  FileUtils.rm_rf('Data/Scripts')
  write('Data/Scripts/001_a.rb', 'a')
  write('Data/Scripts/002_b.txt', 'b')

  loader = <<~LOADER
    def load_scripts_from_folder(path)
    Dir.entries(path).sort.each do |f|
    next if f.start_with?('.')
    eval(File.read("\#{path}/\#{f}"), nil, f)
    end
    end
  LOADER
  out = MKXPScriptFolder.expand([section('Main', "#{loader}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb 002_b.txt], 'a loader whose blocks end at the column of def')
end

def assert_loader_calls_other_methods
  FileUtils.rm_rf('Data/Scripts')
  write('Data/Scripts/001_a.rb', 'a')
  write('Data/Scripts/meta.txt', 'not ruby')

  loader = <<~LOADER
    def script_file?(f) f != 'meta.txt' end
    $started = true
    def load_scripts_from_folder(path)
      Dir.entries(path).sort.each do |f|
        eval(File.read("\#{path}/\#{f}"), nil, f) if script_file?(f) && !f.start_with?('.')
      end
    end
  LOADER
  $started = false
  out = MKXPScriptFolder.expand([section('Main', "#{loader}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb], 'a loader that calls another method of the section')
  assert_eq($started, false, 'the split runs no other code of the section')
end

def assert_endless_method_runs_no_other_code
  FileUtils.rm_rf('Data/Scripts')
  write('Data/Scripts/001_a.rb', 'a')
  write('Data/Scripts/meta.txt', 'not ruby')

  loader = <<~LOADER
    def script_file?(f) = f != 'meta.txt'
    $started = true
    def load_scripts_from_folder(path)
      Dir.entries(path).sort.each do |f|
        eval(File.read("\#{path}/\#{f}"), nil, f) if script_file?(f) && !f.start_with?('.')
      end
    end
  LOADER
  $started = false
  out = MKXPScriptFolder.expand([section('Main', "#{loader}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb], 'a loader that calls a method without end')
  assert_eq($started, false, 'the split runs no code after a method without end')
end

def assert_section_keeps_its_own_name_and_code
  FileUtils.rm_rf('Data/Scripts')
  write('Data/Scripts/001_a.rb', 'a')
  write('Data/Scripts/002_b.rb', 'b')

  loader = <<~LOADER
    def load_scripts_from_folder(path)
      code = ''
      Dir.entries(path).sort.each do |f|
        next if f.start_with?('.')
        code.replace(File.read("\#{path}/\#{f}"))
        eval(code, nil, nil)
      end
    end
  LOADER
  out = MKXPScriptFolder.expand([section('Main', "#{loader}#{CALL}")], 0)
  assert_eq(out && out.drop(1).map { |s| s[3] }, %w[a b], 'a loader that reuses one string for the code')
  assert_eq(out.drop(1).map { |s| s[1] }, ['', ''], 'a loader that gives no file name')

  loader = <<~LOADER
    def load_scripts_from_folder(path)
      name = ''
      Dir.entries(path).sort.each do |f|
        next if f.start_with?('.')
        name.replace(f)
        eval(File.read("\#{path}/\#{f}"), nil, name)
      end
    end
  LOADER
  out = MKXPScriptFolder.expand([section('Main', "#{loader}#{CALL}")], 0)
  assert_eq(out && out.drop(1).map { |s| s[1] }, %w[001_a.rb 002_b.rb], 'a loader that reuses one string for the name')
end

def assert_block_comment_is_not_a_method
  FileUtils.rm_rf('Data/Scripts')
  write('Data/Scripts/001_a.rb', 'a')

  loader = <<~LOADER
    def load_scripts_from_folder(path)
      Dir.entries(path).sort.each do |f|
        eval(File.read("\#{path}/\#{f}"), nil, f) unless f.start_with?('.')
      end
    end
    =begin
    def load_scripts_from_folder(path)
    end
    =end
  LOADER
  out = MKXPScriptFolder.expand([section('Main', "#{loader}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb], 'a loader in a =begin block comment')
end

def assert_loader_in_a_string_does_not_drop_the_files
  FileUtils.rm_rf('Data/Scripts')
  write('Data/Scripts/001_a.rb', 'a')

  example = "EXAMPLE = <<TEXT\ndef load_scripts_from_folder(path)\nend\nTEXT\n"
  out = MKXPScriptFolder.expand([section('Main', "#{ALL_FILES_LOADER}#{example}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb], 'an empty loader in a heredoc')
end

def assert_loader_that_cannot_run_takes_the_rb_files
  FileUtils.rm_rf('Data/Scripts')
  write('Data/Scripts/001_a.rb', 'a')
  write('Data/Scripts/002_b.txt', 'b')

  constant = "SKIP = ['meta.txt']\n#{ALL_FILES_LOADER.sub('eval(code, nil, f)', 'eval(code, nil, f) unless SKIP.include?(f)')}"
  out = MKXPScriptFolder.expand([section('Main', "#{constant}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb], 'a loader that reads a constant of the section')

  legacy = "case 1\nwhen 1: nil\nend\n#{ALL_FILES_LOADER}"
  out = MKXPScriptFolder.expand([section('Main', "#{legacy}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb], 'a section with Ruby 1.8 syntax')

  quiet = ALL_FILES_LOADER.sub('eval(code, nil, f)', 'nil')
  out = MKXPScriptFolder.expand([section('Main', "#{quiet}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb], 'a loader that gives no file')
end

def assert_loader_keeps_the_encoding_of_the_section
  FileUtils.rm_rf('Data/Scripts')
  write('Data/Scripts/001_a.rb', 'a')
  write('Data/Scripts/002_b.txt', 'b')

  binary = ALL_FILES_LOADER.sub('eval(code, nil, f)', "eval(code, nil, f) if 'é'.encoding == Encoding::ASCII_8BIT")
  out = MKXPScriptFolder.expand([section('Main', "# encoding: ASCII-8BIT\n#{binary}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb 002_b.txt], 'a loader in a section with an encoding line')
end

def assert_loader_with_other_eval_runs_no_file
  FileUtils.rm_rf('Data/Scripts')
  write('Data/Scripts/001_a.rb', '$ran_in_split = true')

  ['Kernel.eval(code, nil, f)', 'send(:eval, code, nil, f)', 'TOPLEVEL_BINDING.eval(code)',
   'Kernel.public_method(:eval).call(code, nil, f)', 'Class.new { eval(code, nil, f) }',
   'system("true") && eval(code, nil, f)'].each do |call|
    $ran_in_split = false
    loader = ALL_FILES_LOADER.sub('eval(code, nil, f)', call)
    out = MKXPScriptFolder.expand([section('Main', "#{loader}#{CALL}")], 0)
    assert_eq([$ran_in_split, out && out.map { |s| s[1] }], [false, %w[Main 001_a.rb]], "a loader that calls #{call}")
  end

  $ran_in_split = false
  own_eval = "def eval(code, *)\n  Kernel.eval(code)\nend\n#{ALL_FILES_LOADER}"
  out = MKXPScriptFolder.expand([section('Main', "#{own_eval}#{CALL}")], 0)
  assert_eq([$ran_in_split, out && out.map { |s| s[1] }], [false, %w[Main 001_a.rb]], 'a section that defines eval')

  own_instance_eval = "def instance_eval(*)\n  super(File.read('Data/Scripts/001_a.rb'))\nend\n#{ALL_FILES_LOADER}"
  out = MKXPScriptFolder.expand([section('Main', "#{own_instance_eval}#{CALL}")], 0)
  assert_eq([$ran_in_split, out && out.map { |s| s[1] }], [false, %w[Main 001_a.rb]],
            'a section that defines instance_eval')

  own_sections = "def sections\n  ['x']\nend\n#{ALL_FILES_LOADER}"
  out = MKXPScriptFolder.expand([section('Main', "#{own_sections}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb], 'a section that defines sections')

  $set_in_split = false
  global = ALL_FILES_LOADER.sub('eval(code, nil, f)', '$set_in_split = true')
  MKXPScriptFolder.expand([section('Main', "#{global}#{CALL}")], 0)
  assert_eq($set_in_split, false, 'a loader that sets a global variable')

  writer = ALL_FILES_LOADER.sub('eval(code, nil, f)', 'File.open(path + "/" + f, "w") { |w| w << "x" }')
  MKXPScriptFolder.expand([section('Main', "#{writer}#{CALL}")], 0)
  assert_eq(File.read('Data/Scripts/001_a.rb'), '$ran_in_split = true', 'a loader that opens a file to write')

  path_change = ALL_FILES_LOADER.sub('eval(code, nil, f)', '$LOAD_PATH << path')
  MKXPScriptFolder.expand([section('Main', "#{path_change}#{CALL}")], 0)
  assert_eq($LOAD_PATH.include?('Data/Scripts'), false, 'a loader that changes the load path')

  no_code = ALL_FILES_LOADER.sub('eval(code, nil, f)', 'eval(nil, nil, f)')
  out = MKXPScriptFolder.expand([section('Main', "#{no_code}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[3].class }, [String, String], 'a loader that evals no code')

  ivar = ALL_FILES_LOADER.sub('eval(code, nil, f)', '(@sections ||= []) << f; eval(code, nil, f)')
  out = MKXPScriptFolder.expand([section('Main', "#{ivar}#{CALL}")], 0)
  assert_eq(out && out.map(&:class), [Array, Array], 'a loader that uses the name of the record list')

  appender = ALL_FILES_LOADER.sub('eval(code, nil, f)', 'eval(code, nil, f) << f')
  out = MKXPScriptFolder.expand([section('Main', "#{appender}#{CALL}")], 0)
  assert_eq(out && out.map(&:class), [Array, Array], 'a loader that adds to what eval returns')

  waiter = ALL_FILES_LOADER.sub('eval(code, nil, f)', 'until eval(code, nil, f); end')
  out = MKXPScriptFolder.expand([section('Main', "#{waiter}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb], 'a loader that waits for eval to return true')

  grower = ALL_FILES_LOADER.sub('eval(code, nil, f)', 'files.push(f) unless eval(code, nil, f)')
  out = MKXPScriptFolder.expand([section('Main', "#{grower}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb], 'a loader that adds files until eval returns true')

  spinner = ALL_FILES_LOADER.sub('eval(code, nil, f)', 'eval(code, nil, f); while true; end')
  out = MKXPScriptFolder.expand([section('Main', "#{spinner}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb], 'a loader with a loop that makes no call')

  recursive = ALL_FILES_LOADER.sub('eval(code, nil, f)', "eval(code, nil, f); load_scripts_from_folder(path)")
  out = MKXPScriptFolder.expand([section('Main', "#{recursive}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb], 'a loader that calls itself without end')

  setter = ALL_FILES_LOADER.sub('eval(code, nil, f)', 'Encoding.default_internal ||= Encoding::UTF_8; eval(code, nil, f)')
  out = MKXPScriptFolder.expand([section('Main', "#{setter}#{CALL}")], 0)
  assert_eq([Encoding.default_internal, out && out.map { |s| s[1] }], [nil, %w[Main 001_a.rb]],
            'a loader that sets an attribute with ||=')

  File.open('Data/handle.txt', 'w') do |io|
    handle = ALL_FILES_LOADER.sub('eval(code, nil, f)', "File.open(#{io.fileno}) { |w| w << 'x' }; eval(code, nil, f)")
    out = MKXPScriptFolder.expand([section('Main', "#{handle}#{CALL}")], 0)
    assert_eq([io.closed?, out && out.map { |s| s[1] }], [false, %w[Main 001_a.rb]], 'a loader that opens a file handle')
  end
  assert_eq(File.read('Data/handle.txt'), '', 'a loader that writes to a file handle')

  $RGSS_SCRIPTS = [section('Main', 'x')]
  cleaner = ALL_FILES_LOADER.sub('eval(code, nil, f)', '$RGSS_SCRIPTS.replace([]); eval(code, nil, f)')
  MKXPScriptFolder.expand([section('Main', "#{cleaner}#{CALL}")], 0)
  assert_eq($RGSS_SCRIPTS.size, 1, 'a loader that empties the script list')

  truncate = ALL_FILES_LOADER.sub('eval(code, nil, f)', 'File.read(path + "/" + f, mode: "w+"); eval(code, nil, f)')
  MKXPScriptFolder.expand([section('Main', "#{truncate}#{CALL}")], 0)
  assert_eq(File.read('Data/Scripts/001_a.rb'), '$ran_in_split = true', 'a loader that reads a file in a write mode')
end

def assert_method_continues_on_the_next_line
  FileUtils.rm_rf('Data/Scripts')
  write('Data/Scripts/001_a.rb', 'a')
  write('Data/Scripts/meta.txt', 'not ruby')

  loader = <<~LOADER
    def script_file?(f) = !f.start_with?('é') && f
      .end_with?('.rb')
    $started = true
    def load_scripts_from_folder(path)
      Dir.entries(path).sort.each do |f|
        eval(File.read("\#{path}/\#{f}"), nil, f) if script_file?(f)
      end
    end
  LOADER
  $started = false
  out = MKXPScriptFolder.expand([section('Main', "#{loader}#{CALL}")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb], 'a method that goes on after a line with an accent')
  assert_eq($started, false, 'the split runs no code after that method')
end

def assert_loader_filter_decides
  FileUtils.rm_rf('Data/Scripts')
  write('Data/Scripts/.hidden.rb', 'hidden file')
  write('Data/Scripts/001_a.rb', 'a')
  write('Data/Scripts/002_upper.RB', 'upper')
  write('Data/Scripts/001_plugin/meta.txt', "Name       = Tip Cards\r\nVersion    = 1.2\r\n")
  write('Data/Scripts/001_plugin/001_scene.rb', 'scene')
  write('Data/Scripts/.git/001_hidden.rb', 'hidden')

  out = MKXPScriptFolder.expand([section('Main', "#{RUBY_FILES_LOADER}#{CALL}")], 0)
  assert_eq(out.map { |s| s[1] }, %w[Main .hidden.rb 001_a.rb 002_upper.RB 001_scene.rb],
            'a loader that takes only .rb files outside dot folders')
end

def assert_unsorted_loader_gets_the_windows_order
  FileUtils.rm_rf('Data/Scripts')
  names = %w[a.rb B.rb c.rb ß.rb T.rb 010_x.rb 001_y.rb 999_Main.rb 050_z.rb 002_w.rb 020_v.rb 005_u.rb]
  names.reverse_each { |name| write("Data/Scripts/#{name}", name) }
  windows = %w[001_y.rb 002_w.rb 005_u.rb 010_x.rb 020_v.rb 050_z.rb 999_Main.rb a.rb B.rb c.rb T.rb ß.rb]

  { 'foreach' => 'Dir.foreach(path) { |f| eval(File.read(path + "/" + f), nil, f) if f.end_with?(".rb") }',
    'entries' => 'Dir.entries(path).each { |f| eval(File.read(path + "/" + f), nil, f) if f.end_with?(".rb") }',
    'children' => 'Dir.children(path).each { |f| eval(File.read(path + "/" + f), nil, f) }',
    'each_child' => 'Dir.each_child(path) { |f| eval(File.read(path + "/" + f), nil, f) }' }.each do |call, body|
    loader = "def load_scripts_from_folder(path)\n  #{body}\nend\n"
    out = MKXPScriptFolder.expand([section('Main', "#{loader}#{CALL}")], 0)
    assert_eq(out && out.drop(1).map { |s| s[1] }, windows, "a loader that does not sort Dir.#{call}")
  end
  assert_eq(MKXPScriptFolder::FileList::Dir.foreach('Data/Scripts') {}, nil, 'Dir.foreach returns nil after a block')
  assert_eq(MKXPScriptFolder::FileList::Dir.each_child('Data/Scripts') {}, nil, 'Dir.each_child returns nil after a block')
  assert_eq(MKXPScriptFolder::FileList::Dir.foreach('Data/Scripts').each {}, nil, 'Dir.foreach without a block returns nil after each')
  assert_eq(MKXPScriptFolder::FileList::Dir.each_child('Data/Scripts').each {}, nil, 'Dir.each_child without a block returns nil after each')
end

def assert_extractor_shape
  FileUtils.rm_rf('Data/Scripts')
  write('Data/Scripts/001_a.rb', 'a')
  write('Data/Scripts/001_folder/001_b.rb', 'b')

  loader = ALL_FILES_LOADER.gsub("\n", "\r\n")
  out = MKXPScriptFolder.expand([section('Main', "#{loader}load_scripts_from_folder(\"Data/Scripts\")")], 0)
  assert_eq(out && out.map { |s| s[1] }, %w[Main 001_a.rb 001_b.rb], 'CRLF, double quotes and no final newline still split')
  assert_eq(out[0][3], loader, 'the CRLF call line is removed')
end

def assert_no_split
  assert_eq(MKXPScriptFolder.expand([section('Main', CALL)], 0), nil, 'a call without the definition')
  assert_eq(MKXPScriptFolder.expand([section('Main', ALL_FILES_LOADER)], 0), nil, 'the definition without the call')
  assert_eq(MKXPScriptFolder.expand([section('Main', "#{ALL_FILES_LOADER}#{CALL.chomp} # go")], 0), nil,
            'a call with more on its line')
  assert_eq(MKXPScriptFolder.expand([section('Main', "#{ALL_FILES_LOADER}load_scripts_from_folder 'Data/Scripts'")], 0),
            nil, 'a call without brackets')
  assert_eq(MKXPScriptFolder.expand([section('Main', "#{ALL_FILES_LOADER}load_scripts_from_folder('Data/Other')")], 0),
            nil, 'a call on another folder')
  assert_eq(MKXPScriptFolder.expand(['not a section'], 0), nil, 'a section that is not an array')
  assert_eq(MKXPScriptFolder.expand([[0, 'Main', '', nil]], 0), nil, 'a section without code')
end

Dir.mktmpdir do |dir|
  Dir.chdir(dir) do
    assert_order_and_shape
    assert_text_file_runs_when_the_loader_takes_it
    assert_loader_filter_decides
    assert_loader_ends_where_ruby_ends_it
    assert_loader_calls_other_methods
    assert_endless_method_runs_no_other_code
    assert_method_continues_on_the_next_line
    assert_section_keeps_its_own_name_and_code
    assert_block_comment_is_not_a_method
    assert_loader_in_a_string_does_not_drop_the_files
    assert_loader_that_cannot_run_takes_the_rb_files
    assert_loader_with_other_eval_runs_no_file
    assert_loader_keeps_the_encoding_of_the_section
    assert_unsorted_loader_gets_the_windows_order
    assert_extractor_shape
    assert_no_split
  end
end

test_passed('script_folder', 65)
