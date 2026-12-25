# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# A MIDI track plays through FluidSynth. When the engine cannot read
# MIDI, it logs "Sound format unsupported" and the track position
# stays at zero.
#
#   tools/run-engine-tests.sh --suite midi_playback.rb

unless defined?(EngineTest)
  harness_path = File.join(File.dirname(__FILE__), 'harness.rb')
  eval(File.read(harness_path), TOPLEVEL_BINDING, harness_path) # rubocop:disable Security/Eval
end

EngineTest.suite('midi-playback', 1)

# One track at 120 beats a minute: a piano note for four beats.
def midi_track(events)
  events += [0x00, 0xFF, 0x2F, 0x00]
  "MTrk#{[events.size].pack('N')}#{events.pack('C*')}"
end

events = [0x00, 0xC0, 0x00, 0x00, 0x90, 0x3C, 0x64, 0x8F, 0x00, 0x80, 0x3C, 0x40]
midi = "MThd#{[6, 0, 1, 480].pack('Nnnn')}#{midi_track(events)}"
# rubocop:disable Style/FileWrite -- File.binwrite is not on Ruby 1.8.
File.open('midi_tone.mid', 'wb') { |file| file.write(midi) }
# rubocop:enable Style/FileWrite

# The engine sends no event when the track starts, so the test reads the
# position at each frame. On a CI runner a position read can take long,
# because it waits for the mixer of OpenAL Soft. So the test counts
# frames, not seconds, and it wants only the first position above zero.
FRAMES = 1200

EngineTest.test('a MIDI track plays') do
  Audio.bgm_play('midi_tone', 100, 100)
  position = 0.0
  frames = 0
  until position > 0 || frames == FRAMES
    Graphics.update
    position = Audio.bgm_pos
    frames += 1
  end
  Audio.bgm_stop
  EngineTest.info('bgm_pos', position)
  EngineTest.info('frames', frames)
  EngineTest.assert(position > 0, "bgm_pos is 0 after #{FRAMES} frames")
end

EngineTest.finish
exit
