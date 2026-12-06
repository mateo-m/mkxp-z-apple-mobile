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
# split defines each method of the section. Indentation does not show
# where a method ends, and a method written as `def f(x) = x` has no
# end. So the split takes the first end or line end that parses.
# A def in a string can replace the real loader. When the loader gives
# no file, the split does not happen and the section runs whole.
module MKXPScriptFolder
  CALL = %r{^[ \t]*load_scripts_from_folder\([ \t]*(["'])Data/Scripts\1[ \t]*\)[ \t]*\r?$}.freeze
  DEF = /^[ \t]*def[ \t]/.freeze
  STOP = /\bend\b|\n/.freeze
  BLOCK_COMMENT = /^=begin\b.*?^=end\b/m.freeze

  # Returns nil when the section at index is not that loader.
  def self.expand(scripts, index)
    main = scripts[index]
    return nil unless main.is_a?(Array) && main[3].is_a?(String)

    code = main[3]
    return nil unless code =~ CALL

    loader = FileList.new
    define_methods(loader, code.gsub(BLOCK_COMMENT, ''))
    return nil unless loader.respond_to?(:load_scripts_from_folder)

    loader.load_scripts_from_folder('Data/Scripts')
    return nil if loader.sections.empty?

    main = main.dup
    main[3] = code.sub(CALL, '')
    scripts[0, index] + [main] + loader.sections + scripts[(index + 1)..-1]
  end

  def self.define_methods(target, code)
    start = 0
    while (start = code.index(DEF, start))
      stop = start
      defined = false
      while !defined && (stop = code.index(STOP, stop))
        stop += code[stop, 1] == "\n" ? 1 : 3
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
