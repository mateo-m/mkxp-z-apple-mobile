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
# running it.
module MKXPScriptFolder
  CALL = %r{^[ \t]*load_scripts_from_folder\([ \t]*(["'])Data/Scripts\1[ \t]*\)[ \t]*\r?$}.freeze
  DEFINITION = /^([ \t]*)def load_scripts_from_folder\b.*?^\1end\b/m.freeze

  # Returns nil when the section at index is not that loader.
  def self.expand(scripts, index)
    main = scripts[index]
    return nil unless main.is_a?(Array) && main[3].is_a?(String)

    code = main[3]
    definition = code[DEFINITION]
    return nil unless definition && code =~ CALL

    main = main.dup
    main[3] = code.sub(CALL, '')
    scripts[0, index] + [main] + sections_of(definition) + scripts[(index + 1)..-1]
  end

  def self.sections_of(definition)
    loader = FileList.new
    loader.instance_eval(definition)
    loader.load_scripts_from_folder('Data/Scripts')
    loader.sections
  end

  class FileList
    attr_reader :sections

    def initialize
      @sections = []
    end

    def eval(code, _binding = nil, name = '', *_line)
      @sections << [0, name, '', code]
    end
  end
end
