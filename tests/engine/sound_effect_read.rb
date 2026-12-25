# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# The first play of a sound effect loads its file on the game thread,
# so the frame waits for it. The Ogg Vorbis decoder asks for one byte
# at a time. The engine must not pass each of these to the kernel as
# one read.
#
#   tools/run-engine-tests.sh --suite sound_effect_read.rb

unless defined?(EngineTest)
  harness_path = File.join(File.dirname(__FILE__), 'harness.rb')
  eval(File.read(harness_path), TOPLEVEL_BINDING, harness_path) # rubocop:disable Security/Eval
end

EngineTest.suite('sound-effect-read', 1)

# The processor time of the game thread. The other threads of the engine
# and the time that a busy CI runner takes away do not count. Ruby 1.8
# and 1.9 have no clock for one thread, so there it is the kernel time
# of the process.
def processor_seconds
  return Process.times.stime unless Process.respond_to?(:clock_gettime)

  Process.clock_gettime(Process::CLOCK_THREAD_CPUTIME_ID)
end

def processor_ms
  before = processor_seconds
  yield
  (processor_seconds - before) * 1000
end

EngineTest.test('the first play of a sound effect reads its file in blocks') do
  each_byte_ms = processor_ms do
    File.open('Audio/SE/read_noise.ogg', 'rb') { |file| file.stat.size.times { file.sysread(1) } }
  end
  play_ms = processor_ms { Audio.se_play('Audio/SE/read_noise', 0) }
  Audio.se_stop
  play = format('%.1f', play_ms)
  each_byte = format('%.1f', each_byte_ms)
  EngineTest.info('each_byte_ms', each_byte)
  EngineTest.info('play_ms', play)
  EngineTest.assert(play_ms < each_byte_ms / 2,
                    "#{play} ms of processor time, and #{each_byte} ms for one read for each byte")
end

EngineTest.finish
exit
