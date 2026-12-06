# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Ruby 1.8 can use the whole stack of the rgss thread.
#
#   tools/run-engine-tests.sh --suite stack_depth.rb --ruby 18
#
# This file must parse on Ruby 1.8.

unless defined?(EngineTest)
  harness_path = File.join(File.dirname(__FILE__), 'harness.rb')
  eval(File.read(harness_path), TOPLEVEL_BINDING, harness_path) # rubocop:disable Security/Eval
end

EngineTest.suite('stack-depth', 1)

$stack_depth = 0

def stack_depth_recurse(depth)
  $stack_depth = depth
  stack_depth_recurse(depth + 1)
end

# A stack check sized from the process limit stops Ruby 1.8 near 5,600
# calls under the 8 MB limit of a Mac and near 650 under the 1 MB limit
# of an iPhone or iPad. The 16 MB rgss thread holds about 12,000.
EngineTest.test('a method recurses 8000 times') do
  begin
    stack_depth_recurse(0)
  rescue SystemStackError
    nil
  end
  EngineTest.info('depth', $stack_depth)
  EngineTest.assert($stack_depth >= 8000, "stopped at #{$stack_depth} calls")
end

EngineTest.finish
exit
