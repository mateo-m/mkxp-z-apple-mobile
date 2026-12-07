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
# syntax change that only the run of the game gives. A call that the
# game loaders do not use can run a file without the eval of the split,
# for example Kernel.eval or an eval in a Class.new block. When the
# loader fails, does not end, gives no file, or has such a call, and
# on Ruby 1.8 and 1.9, which have no parser API, the split takes the
# .rb files.
module MKXPScriptFolder
  CALL = %r{^[ \t]*load_scripts_from_folder\([ \t]*(["'])Data/Scripts\1[ \t]*\)[ \t]*\r?$}.freeze
  DEFINITION = /^[ \t]*def load_scripts_from_folder\b/.freeze
  # Strings, because Ruby 1.8 cannot read some of these names as symbols.
  SAFE_CALLS = %w[
    [] []= + - == != =~ ! << backtrace basename children clone directory? downcase dup each each_child
    each_with_index empty? encoding end_with? entries exist? extname file? foreach gsub gsub! include? join
    length message new open push read reject replace select size sort sort! sort_by split start_with? sub sub!
    to_i to_s upcase
  ].freeze
  UNSAFE_NODES = %w[
    DEFN DEFS CLASS MODULE SCLASS ALIAS VALIAS UNDEF XSTR DXSTR BLOCK_PASS SUPER ZSUPER GASGN COLON3
    IVAR IASGN CVAR CVASGN WHILE UNTIL REDO RETRY OP_ASGN2
  ].freeze
  SAFE_CONSTANTS = %w[Dir File ScriptError StandardError Encoding].freeze
  SAFE_GLOBALS = %w[$! $RGSS_SCRIPTS].freeze
  LOADER_STEPS = 1_000_000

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
    names = definitions.map { |node| node.children[0] }
    loader = FileList.new
    # A method of the section with the name of a method of FileList
    # replaces that method, for example eval or sections.
    return [] if names.any? { |name| loader.respond_to?(name, true) }
    return [] unless definitions.all? { |node| safe?(node.children[1], names) }

    define_methods(loader, code, definitions)
    return [] unless run_loader(loader)

    loader.sections
  rescue StandardError, ScriptError, SystemStackError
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

  def self.safe?(node, own_methods, parent = nil)
    return true unless node.is_a?(RubyVM::AbstractSyntaxTree::Node)
    return false unless safe_node?(node, own_methods, parent)

    node.children.all? { |child| safe?(child, own_methods, node.type) }
  end

  def self.safe_node?(node, own_methods, parent)
    name = node.children[0].to_s
    case node.type
    when :CALL, :QCALL, :OPCALL, :ATTRASGN then safe_call?(node.children[1].to_s, parent)
    when :FCALL, :VCALL then %w[eval raise].include?(name) || own_methods.include?(node.children[0])
    when :CONST then SAFE_CONSTANTS.include?(name)
    when :GVAR then SAFE_GLOBALS.include?(name)
    else !UNSAFE_NODES.include?(node.type.to_s)
    end
  end

  # A block on new can change self, so its eval misses FileList#eval.
  def self.safe_call?(name, parent)
    return false unless SAFE_CALLS.include?(name)

    !(name == 'new' && parent == :ITER)
  end

  # $RGSS_SCRIPTS is the live script list of the engine. The loader of
  # Pokémon Unbreakable Ties reads it only for an error message.
  # A loop that runs forever stops at LOADER_STEPS calls and lines. A
  # loop with no call in it gives no trace event, so safe? refuses the
  # loop nodes.
  def self.run_loader(loader)
    scripts = $RGSS_SCRIPTS
    $RGSS_SCRIPTS = []
    steps = 0
    trace = TracePoint.new(:line, :call, :c_call, :b_call) do
      steps += 1
      throw(:loader_too_long) if steps > LOADER_STEPS
    end
    catch(:loader_too_long) do
      trace.enable { loader.load_scripts_from_folder('Data/Scripts') }
      return steps
    end
    nil
  ensure
    $RGSS_SCRIPTS = scripts
  end

  class FileList
    # The loader's File and Dir are these modules, because Ruby looks up
    # a constant in the class of the loader first. A file handle number
    # opens the engine's own file, so each path must be a String.
    module File
      def self.open(path, mode = 'r', &block)
        raise TypeError, 'the path is not a String' unless path.is_a?(String)
        raise ArgumentError, 'the split opens files only to read' unless %w[r rb].include?(mode)

        ::File.open(path, mode, &block)
      end

      def self.read(path)
        raise TypeError, 'the path is not a String' unless path.is_a?(String)

        ::File.read(path)
      end

      def self.foreach(path, &block)
        File.open(path) { |file| file.each_line(&block) }
      end

      def self.basename(*args)
        ::File.basename(*args)
      end

      def self.directory?(path)
        ::File.directory?(path)
      end

      def self.exist?(path)
        ::File.exist?(path)
      end

      def self.extname(path)
        ::File.extname(path)
      end

      def self.file?(path)
        ::File.file?(path)
      end

      def self.join(*parts)
        ::File.join(*parts)
      end
    end

    # NTFS lists a folder sorted, and APFS lists it in hash order. So a
    # loader that does not sort its files gets the Windows order.
    module Dir
      def self.children(path)
        windows_order(::Dir.children(path))
      end

      def self.each_child(path, &block)
        return enum_for(:each_child, path) unless block

        children(path).each(&block)
        nil
      end

      def self.entries(path)
        windows_order(::Dir.entries(path))
      end

      def self.exist?(path)
        ::Dir.exist?(path)
      end

      def self.foreach(path, &block)
        return enum_for(:foreach, path) unless block

        entries(path).each(&block)
        nil
      end

      def self.windows_order(names)
        names.sort_by { |name| [windows_upcase(name), name] }
      end

      # NTFS maps each letter to one capital letter, so ß stays ß. The
      # loop runs only for such a letter, because the loader counts each
      # step of this code against LOADER_STEPS.
      def self.windows_upcase(name)
        return name unless name.valid_encoding?

        upper = name.upcase
        return upper if upper.length == name.length

        name.each_char.map { |char| (one = char.upcase).length == 1 ? one : char }.join
      end
    end

    attr_reader :sections

    def initialize
      @sections = []
    end

    def eval(code, _binding = nil, name = '', *_line)
      raise TypeError, 'the code to eval is not a String' unless code.is_a?(String)

      @sections << [0, name.to_s.dup, '', code.dup]
      nil
    end
  end
end
