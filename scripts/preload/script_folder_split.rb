# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# The script extractor of Essentials v21 games (Pokémon Re:Union)
# leaves one Scripts.rxdata section that defines
# load_scripts_from_folder and calls it on Data/Scripts, and the last
# file it evals runs the game loop. The engine runs its postloads
# before the last section, so they would run before any game class
# exists. binding-mri.cpp calls MKXPScriptFolder.expand to split that
# section into the loader's definitions plus one section per file.
# Games change the loader's file filter. Relict keeps a meta.txt that
# is not Ruby next to its plugin scripts, and Pokémon Unbreakable Ties
# evals .txt files that replace its .rb files. So the split runs the
# game's own loader, with an eval that keeps each file instead of
# running it. The loader can call other methods of the section, so the
# split defines each top-level method of the section, with the bounds
# that the Ruby parser gives. The loader can need a constant or a
# syntax change that only the run of the game gives, or it can run a
# file through a call other than a plain eval. When the loader fails,
# gives no file, or has such a call, and on Ruby 1.8 and 1.9, which have
# no parser API, the split takes the .rb files.
module MKXPScriptFolder
  CALL = %r{^[ \t]*load_scripts_from_folder\([ \t]*(["'])Data/Scripts\1[ \t]*\)[ \t]*\r?$}.freeze
  DEFINITION = /^[ \t]*def load_scripts_from_folder\b/.freeze
  # rubocop:disable Style/SymbolArray -- `%i` does not parse on Ruby 1.8.
  CODE_RUNNERS = [
    :eval, :instance_eval, :instance_exec, :class_eval, :class_exec, :module_eval, :module_exec,
    :load, :require, :require_relative, :send, :__send__, :public_send,
    :method, :public_method, :singleton_method, :instance_method, :public_instance_method,
    :define_method, :define_singleton_method, :bind_call, :call
  ].freeze
  # rubocop:enable Style/SymbolArray

  # Returns nil when the section at index is not that loader.
  def self.expand(scripts, index)
    main = scripts[index]
    return nil unless main.is_a?(Array) && main[3].is_a?(String)

    code = main[3]
    return nil unless code =~ DEFINITION && code =~ CALL

    sections = loader_sections(code)
    sections = sections_in('Data/Scripts') if sections.empty?
    main = main.dup
    main[3] = code.sub(CALL, '')
    scripts[0, index] + [main] + sections + scripts[(index + 1)..-1]
  end

  def self.loader_sections(code)
    return [] unless defined?(RubyVM::AbstractSyntaxTree)

    definitions = top_level_definitions(code)
    return [] if definitions.any? { |node| runs_code_elsewhere?(node) }

    loader = FileList.new
    define_methods(loader, code, definitions)
    loader.load_scripts_from_folder('Data/Scripts')
    loader.sections
  rescue StandardError, ScriptError
    []
  end

  def self.sections_in(path)
    entries = Dir.entries(path) - ['.', '..']
    folders, files = entries.partition { |f| File.directory?("#{path}/#{f}") }
    folders = folders.reject { |f| f =~ /^\./ }
    files = files.grep(/\.rb$/i)
    sections = files.sort.map { |f| [0, f, '', File.read("#{path}/#{f}")] }
    folders.sort.each { |f| sections.concat(sections_in("#{path}/#{f}")) }
    sections
  end

  # Node#source of Ruby 3.1 cuts characters at byte columns, so this
  # cuts the bytes itself. Each cut keeps the encoding line of the
  # section, because the engine adds one to some sections.
  def self.define_methods(target, code, definitions)
    encoding_line = code.b[/\A(?:#![^\n]*\n)?(#[^\n]*coding[:=][^\n]*\n)/, 1]
    line_starts = [0]
    code.each_line { |line| line_starts << (line_starts.last + line.bytesize) }
    definitions.each do |node|
      from = line_starts[node.first_lineno - 1] + node.first_column
      to = line_starts[node.last_lineno - 1] + node.last_column
      target.instance_eval(encoding_line.to_s + code.byteslice(from, to - from))
    end
  end

  def self.top_level_definitions(code)
    body = RubyVM::AbstractSyntaxTree.parse(code).children[2]
    nodes = body && body.type == :BLOCK ? body.children : [body]
    nodes.select { |node| node && node.type == :DEFN }
  end

  # Only a plain eval reaches FileList#eval.
  def self.runs_code_elsewhere?(node)
    return false unless node.is_a?(RubyVM::AbstractSyntaxTree::Node)

    name = case node.type
           when :CALL, :QCALL, :OPCALL then node.children[1]
           when :FCALL, :VCALL then node.children[0]
           end
    return true if CODE_RUNNERS.include?(name) && !(node.type == :FCALL && name == :eval)

    node.children.any? { |child| runs_code_elsewhere?(child) }
  end

  class FileList
    attr_reader :sections

    def initialize
      @sections = []
    end

    def eval(code, _binding = nil, name = '', *_line)
      @sections << [0, name.to_s.dup, '', code.dup]
    end
  end
end
