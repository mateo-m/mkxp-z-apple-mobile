# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Essentials v21 picks the frame of a battle animation by the clock, so
# a slow update, or fast-forward at 4x, skips frames. A change of the
# background (timing type 2) or the foreground (4) saves its start
# values only on its first frame. When that frame was skipped, the next
# one read them as nil and stopped the battle. Such a change now starts
# from the values on the screen.
module MkxpSkippedAnimationFrames
  def self.save_start(timing, frame, type, graphic, color, old) # rubocop:disable Metrics/ParameterLists
    return unless old && old.empty?

    running = timing.any? do |i|
      i.timingType == type && i.frame < frame && frame <= i.frame + i.duration
    end
    return unless running

    old.replace(
      if graphic.bitmap.nil?
        [0, 0, color.opacity, color.color.clone]
      else
        [graphic.ox, graphic.oy, graphic.opacity, graphic.color.clone]
      end
    )
  end
end

# Not a prepend: a plugin that loads later and aliases playTiming would
# alias the prepended method, and its super would call the plugin again
# without end.
if defined?(PBAnimation) && PBAnimation.method_defined?(:playTiming)
  class PBAnimation
    original = instance_method(:playTiming)
    define_method(:playTiming) do |*args|
      frame, bg_graphic, bg_color, fo_graphic, fo_color, oldbg, oldfo = args
      MkxpSkippedAnimationFrames.save_start(@timing, frame, 2, bg_graphic, bg_color, oldbg)
      MkxpSkippedAnimationFrames.save_start(@timing, frame, 4, fo_graphic, fo_color, oldfo)
      original.bind(self).call(*args)
    end
  end
end
