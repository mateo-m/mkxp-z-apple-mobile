# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Essentials v21 picks the frame of a battle animation by the clock, so
# a slow update, or fast-forward at 4x, skips frames. A change of the
# background (timing type 2) or the foreground (4) saves its start
# values only on its first frame. When that frame was skipped, the next
# one read them as nil and stopped the battle. Such a change now starts
# from the values on the screen.
module MkxpSkippedAnimationFrames
  # rubocop:disable Metrics/ParameterLists -- the arguments that Essentials passes
  def playTiming(frame, bg_graphic, bg_color, fo_graphic, fo_color, oldbg = [], oldfo = [], *rest)
    __mkxp_save_start(frame, 2, bg_graphic, bg_color, oldbg)
    __mkxp_save_start(frame, 4, fo_graphic, fo_color, oldfo)
    super
  end

  private

  def __mkxp_save_start(frame, type, graphic, color, old)
    return unless old.empty?

    running = @timing.any? do |i|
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
  # rubocop:enable Metrics/ParameterLists
end

# Essentials before v21 counts frames, and skips none. Those that run on
# a Ruby without prepend need no guard.
if defined?(PBAnimation) &&
   PBAnimation.method_defined?(:playTiming) && PBAnimation.respond_to?(:prepend, true)
  PBAnimation.send(:prepend, MkxpSkippedAnimationFrames) # rubocop:disable Lint/SendWithMixinArgument -- private on Ruby 2.0
end
