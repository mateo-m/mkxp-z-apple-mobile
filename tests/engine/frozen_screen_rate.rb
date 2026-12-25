# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# The frame rate of a frozen screen. A game calls Graphics.update on a
# frozen screen to wait, for example between the event commands
# "Prepare for Transition" and "Execute Transition". Each call must
# take one frame and count one frame, as on a screen that is not
# frozen. This is also true under fast-forward and after a slow step
# of the game.
#
#   tools/run-engine-tests.sh --suite frozen_screen_rate.rb
#   tools/run-engine-tests.sh --suite frozen_screen_rate.rb --fast-forward 4

unless defined?(EngineTest)
  harness_path = File.join(File.dirname(__FILE__), 'harness.rb')
  eval(File.read(harness_path), TOPLEVEL_BINDING, harness_path) # rubocop:disable Security/Eval
end

EngineTest.suite('frozen-screen-rate', 3)

MULTIPLIER = [(ENV['MKXP_TEST_FAST_FORWARD'] || '1').to_i, 1].max
EngineTest.info('multiplier', MULTIPLIER)

FRAMES = 80
UPDATES = FRAMES * MULTIPLIER
FRAME_SECONDS = 1.0 / Graphics.frame_rate

# Gives the seconds of each frame. Under fast-forward, a frame is as
# many updates as the multiplier.
def timed_frames
  times = [Time.now]
  UPDATES.times do
    Graphics.update
    times << Time.now
  end
  times.each_slice(MULTIPLIER).map(&:first).each_cons(2).map { |from, to| to - from }
end

# A CI runner can stop the engine for more than half a second. That
# makes some frames longer, so the test takes a frame from the fastest
# quarter.
def fast_frame(frames)
  frames.sort[frames.size / 4]
end

normal = timed_frames
Graphics.freeze
count = Graphics.frame_count
frozen = timed_frames
frozen_count = Graphics.frame_count - count
sleep(1)
late = timed_frames
Graphics.transition(0)

EngineTest.test('Graphics.update on a frozen screen takes one frame') do
  expected = [FRAME_SECONDS, fast_frame(normal)].max
  message = format('%<frozen>.1f ms frozen, and a frame takes %<expected>.1f ms',
                   :frozen => fast_frame(frozen) * 1000, :expected => expected * 1000)
  EngineTest.assert(fast_frame(frozen) < expected * 1.5, message)
end

EngineTest.test('Graphics.update on a frozen screen counts one frame') do
  EngineTest.assert_equal(UPDATES, frozen_count, 'frame count')
end

# A slow runner makes the frames longer and never shorter, so the test
# compares with the frame rate that the game asks for.
EngineTest.test('a frozen screen does not run faster to catch up on a slow step') do
  seconds = late.inject(:+)
  expected = FRAMES * FRAME_SECONDS
  message = format('%<frames>d frames took %<seconds>.2f s after the slow step, not %<expected>.2f s',
                   :frames => FRAMES, :seconds => seconds, :expected => expected)
  EngineTest.assert(seconds > expected * 0.75, message)
end

EngineTest.finish
exit
