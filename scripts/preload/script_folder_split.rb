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
# that the Ruby parser gives. Ruby 1.8 and 1.9 have no parser API, so
# there the split takes the first end after a def that parses. The
# loader can need a constant or a syntax change that only the run of
# the game gives. When the loader fails or gives no file, the split
# takes the .rb files.
module MKXPScriptFolder
  CALL = %r{^[ \t]*load_scripts_from_folder\([ \t]*(["'])Data/Scripts\1[ \t]*\)[ \t]*\r?$}.freeze
  DEFINITION = /^[ \t]*def load_scripts_from_folder\b/.freeze
  DEF = /^[ \t]*def[ \t]/.freeze
  END_WORD = /\bend\b/.freeze
  BLOCK_COMMENT = /^=begin\b.*?^=end\b/m.freeze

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
    loader = FileList.new
    if defined?(RubyVM::AbstractSyntaxTree)
      define_parsed_methods(loader, code)
    else
      define_scanned_methods(loader, code.gsub(BLOCK_COMMENT, ''))
    end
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
  # cuts the bytes itself.
  def self.define_parsed_methods(target, code)
    line_starts = [0]
    code.each_line { |line| line_starts << (line_starts.last + line.bytesize) }
    body = RubyVM::AbstractSyntaxTree.parse(code).children[2]
    nodes = body && body.type == :BLOCK ? body.children : [body]
    nodes.each do |node|
      next unless node && node.type == :DEFN

      from = line_starts[node.first_lineno - 1] + node.first_column
      to = line_starts[node.last_lineno - 1] + node.last_column
      target.instance_eval(code.byteslice(from, to - from))
    end
  end

  def self.define_scanned_methods(target, code)
    start = 0
    while (start = code.index(DEF, start))
      stop = start
      defined = false
      while !defined && (stop = code.index(END_WORD, stop))
        stop += 3
        begin
          target.instance_eval(code[start...stop])
          defined = true
        rescue SyntaxError
          nil
        end
      end
      start = defined ? stop : start + 1
    end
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
