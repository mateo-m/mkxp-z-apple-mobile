#!/usr/bin/env ruby
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Tests for scripts/postload/pokemon_animation_compat.rb: a battle
# animation of Pokemon Essentials v21 goes on when the frame that starts
# a colour change was skipped.
# Run: ruby mkxp-z-apple-mobile/tools/test_animation_compat.rb

require_relative 'assertion_count'

def assert_eq(actual, expected, label)
  asserted
  return if actual == expected

  warn "FAIL: #{label}\n  expected: #{expected.inspect}\n  actual:   #{actual.inspect}"
  exit 1
end

Shade = Struct.new(:red)
Layer = Struct.new(:bitmap, :ox, :oy, :opacity, :color)
Timing = Struct.new(:frame, :duration, :timingType, :opacity, :red)

# The parts of playTiming in Essentials v21 that the fault needs: a
# change starts from the values that its first frame saved.
class PBAnimation
  def initialize(timing)
    @timing = timing
  end

  def playTiming(frame, bg_graphic, bg_color, fo_graphic, fo_color, oldbg = [], oldfo = [], _user = nil)
    changes = { 2 => [bg_graphic, bg_color, oldbg], 4 => [fo_graphic, fo_color, oldfo] }
    @timing.each do |i|
      next if i.duration <= 0 || i.frame + i.duration < frame || i.frame >= frame

      graphic, color, old = changes[i.timingType]
      layer = graphic.bitmap.nil? ? color : graphic
      fraction = (frame - i.frame).to_f / i.duration
      layer.opacity = old[2] + ((i.opacity - old[2]) * fraction) if i.opacity
      layer.color = Shade.new(old[3].red + ((i.red - old[3].red) * fraction))
    end
    @timing.each do |i|
      next if i.frame != frame

      graphic, color, old = changes[i.timingType]
      layer = graphic.bitmap.nil? ? color : graphic
      old.replace([layer.ox, layer.oy, layer.opacity, layer.color.clone])
    end
  end
end

# The values of the changed layer after each frame that is drawn.
def play(frames, type, bitmap, timing = [Timing.new(4, 4, type, 200, 100)])
  layers = Array.new(4) { |i| Layer.new(i.even? ? bitmap : nil, 0, 0, 0, Shade.new(20)) }
  animation = PBAnimation.new(timing)
  oldbg = []
  oldfo = []
  layer = layers[(type == 2 ? 0 : 2) + (bitmap ? 0 : 1)]
  frames.map do |frame|
    animation.playTiming(frame, *layers, oldbg, oldfo, nil)
    [layer.opacity, layer.color.red]
  end
end

CASES = [[2, nil], [2, :bitmap], [4, nil], [4, :bitmap]].freeze
before = CASES.map { |type, bitmap| play((0..10).to_a, type, bitmap) }

2.times do
  load File.expand_path('../scripts/postload/pokemon_animation_compat.rb', __dir__)
end

CASES.each_with_index do |(type, bitmap), i|
  name = "type #{type}, #{bitmap ? 'graphic' : 'colour'}"
  assert_eq(play((0..10).to_a, type, bitmap), before[i], "#{name}: no change when each frame is drawn")
  assert_eq(play([3, 6, 8], type, bitmap), [[0, 20], [100, 60], [200, 100]], "#{name}: the start was skipped")
  assert_eq(play([0, 12], type, bitmap), [[0, 20], [0, 20]], "#{name}: the whole change was skipped")
end

two = [Timing.new(1, 2, 2, 100, 40), Timing.new(6, 2, 2, 200, 80)]
assert_eq(play([0, 2, 3, 6, 7], 2, nil, two).last, [150, 60], 'a second change starts from the first one')

assert_eq(play([8], 2, nil), [[200, 100]], 'only the last frame of a change is drawn')

layers = Array.new(4) { Layer.new(:bitmap, 3, 5, 0, Shade.new(20)) }
oldbg = []
animation = PBAnimation.new([Timing.new(4, 4, 2, 200, 100), Timing.new(1, 2, 4, 200, 100)])
animation.playTiming(2, *layers, oldbg, [])
layers[0].opacity = 100
animation.playTiming(6, *layers, oldbg, [])
assert_eq(oldbg, [3, 5, 100, Shade.new(20)], 'a change starts from the values on the screen at that time')

class PBAnimation
  alias plugin_playTiming playTiming

  def playTiming(*args)
    plugin_playTiming(*args)
  end
end
assert_eq(play([3, 6, 8], 2, nil), [[0, 20], [100, 60], [200, 100]], 'a plugin that aliases playTiming later')

test_passed('test_animation_compat', 16)
