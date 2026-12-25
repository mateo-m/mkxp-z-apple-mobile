# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Input.repeat? under fast-forward. A person holds a key for real
# seconds, but fast-forward runs n updates for each frame on the
# screen. The repeat delay must stay 0.4 s of real time, or a short
# press moves a menu cursor two or more steps. tests/host/host.m reads
# each "key-down" and "key-up" dialog as a key event.
#
# A CI runner can stop the engine for more than half a second, at any
# point. So no check counts the repeats of a press. Each check goes
# through the updates one by one, and compares each repeat, and each
# update without one, with the measured time since the last repeat.
#
#   tools/run-engine-tests.sh --suite input_repeat.rb
#   tools/run-engine-tests.sh --suite input_repeat.rb --fast-forward 4

unless defined?(EngineTest)
  harness_path = File.join(File.dirname(__FILE__), 'harness.rb')
  eval(File.read(harness_path), TOPLEVEL_BINDING, harness_path) # rubocop:disable Security/Eval
end

EngineTest.suite('input-repeat', 6)

SCANCODE_DOWN = 81

FIRST_DELAY = 0.4
NEXT_DELAY = 0.1

# Time.now and the clock of the engine can differ by a few milliseconds.
CLOCK_SLACK = 0.005

# A broken key never repeats, so a press ends after this time.
LONGEST_PRESS = 30

# One Input.update. The engine reads its clock between `before` and
# `after`. `dialogs` is the time spent in dialogs so far, because the
# clock of the engine can stop in a dialog.
Step = Struct.new(:before, :after, :dialogs, :held, :repeated)

$dialogs = 0

def dialog(text)
  start = Time.now
  msgbox(text)
  $dialogs += Time.now - start
end

# Holds the key until the block returns true, and gives the steps that
# saw it down. The block gets the seconds since the press and the number
# of repeats, after each step.
def hold_key(held, repeated)
  dialog("key-down #{SCANCODE_DOWN}")
  steps = []
  start = Time.now
  released = false
  loop do
    Graphics.update
    before = Time.now
    Input.update
    step = Step.new(before, Time.now, $dialogs, held.call, repeated.call)
    steps << step if step.held
    break if steps.any? && !step.held

    timed_out = Time.now - start > LONGEST_PRESS
    break if released && timed_out
    next if released
    next unless timed_out || (steps.any? && yield(step.after - steps.first.after, steps.count(&:repeated)))

    dialog("key-up #{SCANCODE_DOWN}")
    released = true
  end
  steps
end

def hold_down_key(&block)
  hold_key(proc { Input.press?(Input::DOWN) }, proc { Input.repeat?(Input::DOWN) }, &block)
end

# Fails for a repeat that came before its delay, and for an update after
# the delay that did not repeat.
def check_repeats(press, steps)
  last = press
  delay = FIRST_DELAY
  steps.each do |step|
    longest = step.after - last.before
    shortest = step.before - last.after - (step.dialogs - last.dialogs)
    times = { :longest => longest, :shortest => shortest, :delay => delay }
    if step.repeated
      message = format('a repeat came after %<longest>.3f s, not after %<delay>.1f s', times)
      EngineTest.assert(longest > delay - CLOCK_SLACK, message)
      last = step
      delay = NEXT_DELAY
    else
      message = format('no repeat after %<shortest>.3f s, and one is due after %<delay>.1f s', times)
      EngineTest.assert(shortest < delay + CLOCK_SLACK, message)
    end
  end
end

def check_press(steps)
  EngineTest.assert(steps.any?, 'Input.press? never saw the key')
  press = steps.first
  EngineTest.assert(press.repeated, 'Input.repeat? is not true at the press')
  check_repeats(press, steps.drop(1))
end

EngineTest.test('a press of 0.25 s repeats once') do
  check_press(hold_down_key { |seconds, _repeats| seconds >= 0.25 })
end

# A slow step, such as a map that loads, must not make the next press
# repeat sooner.
EngineTest.test('a press of 0.25 s right after a slow step repeats once') do
  sleep 2
  Graphics.update
  check_press(hold_down_key { |seconds, _repeats| seconds >= 0.25 })
end

EngineTest.test('a press of 1 s repeats as at normal speed') do
  check_press(hold_down_key { |seconds, _repeats| seconds >= 1.0 })
end

# The 0.15 s held at 4x still count as 0.15 s after the switch to 1x.
EngineTest.test('a press of 0.3 s repeats once when fast-forward stops during the press') do
  dialog('fast-forward 4')
  stopped = false
  steps = hold_down_key do |seconds, _repeats|
    if seconds >= 0.15 && !stopped
      dialog('fast-forward 1')
      stopped = true
    end
    seconds >= 0.3
  end
  dialog('fast-forward 0')
  check_press(steps)
end

# The sleep makes the third repeat late, and the fourth must still wait
# 0.1 s.
EngineTest.test('a held key repeats 0.1 s after its last repeat when fast-forward starts') do
  dialog('fast-forward 1')
  started = false
  steps = hold_down_key do |_seconds, repeats|
    if repeats == 2 && !started
      dialog('fast-forward 4')
      sleep 0.25
      started = true
    end
    repeats >= 4
  end
  dialog('fast-forward 0')
  check_press(steps)
end

# Input.repeatex? first sees a key as held one update after the press,
# so that update does not repeat. The delay still starts at the press.
EngineTest.test('Input.repeatex? repeats 0.4 s after the press also when a slow step follows it') do
  slowed = false
  steps = hold_key(proc { Input.pressex?(:DOWN) }, proc { Input.repeatex?(:DOWN) }) do |_seconds, repeats|
    sleep 0.5 unless slowed
    slowed = true
    repeats >= 1
  end
  EngineTest.assert(steps.size > 2, "Input.pressex? saw the key in #{steps.size} updates")
  check_repeats(steps.first, steps.drop(2))
end

EngineTest.finish
exit
