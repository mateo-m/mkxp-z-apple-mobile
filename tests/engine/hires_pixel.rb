# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# With enableHires, get_pixel on a bitmap reads its high-res copy. It
# must give the values that RPG Maker gives: a fully clear pixel keeps
# its color, and a pixel outside the bitmap is 0, 0, 0, 0. The screen
# has more pixels than the game asks for, so a clip box covers more
# pixels on the screen than on a bitmap. Run it with high-res on, at
# both texture scales:
#
#   tools/run-engine-tests.sh --suite hires_pixel.rb \
#       --config '{"enableHires":true,"framebufferScalingFactor":2}'
#   tools/run-engine-tests.sh --suite hires_pixel.rb \
#       --config '{"enableHires":true,"textureScalingFactor":2,"framebufferScalingFactor":2}'
#
# This file must parse on Ruby 1.8, 1.9, and 3.x.

unless defined?(EngineTest)
  harness_path = File.join(File.dirname(__FILE__), 'harness.rb')
  eval(File.read(harness_path), TOPLEVEL_BINDING, harness_path) # rubocop:disable Security/Eval
end

EngineTest.suite('hires-pixel', 7)

SIZE = 32

EngineTest.test('the bitmap has a high-res copy') do
  EngineTest.bitmap(SIZE, SIZE) do |bitmap|
    EngineTest.refute_equal(nil, bitmap.hires, 'Bitmap#hires')
    EngineTest.info('hires_size', "#{bitmap.hires.width}x#{bitmap.hires.height}")
  end
end

EngineTest.test('a new bitmap reads 0, 0, 0, 0') do
  EngineTest.bitmap(SIZE, SIZE) do |bitmap|
    EngineTest.assert_equal([0, 0, 0, 0], EngineTest.pixel(bitmap, [0, 0]), 'pixel 0, 0')
  end
end

EngineTest.test('a fully clear pixel keeps its color') do
  EngineTest.bitmap(SIZE, SIZE, Color.new(255, 128, 0, 0)) do |bitmap|
    EngineTest.assert_equal([255, 128, 0, 0], EngineTest.pixel(bitmap, [3, 3]), 'pixel 3, 3')
  end
end

EngineTest.test('a pixel outside the bitmap reads 0, 0, 0, 0') do
  EngineTest.bitmap(SIZE, SIZE, Color.new(10, 20, 30, 255)) do |bitmap|
    [[SIZE, 0], [0, SIZE], [-1, 0], [0, -1]].each do |point|
      EngineTest.assert_equal([0, 0, 0, 0], EngineTest.pixel(bitmap, point), "pixel #{point.inspect}")
    end
  end
end

# One opaque pixel in the high-res block gives its color, and the
# alpha is the average of the block.
EngineTest.test('a block takes the color of its opaque pixels') do
  EngineTest.bitmap(SIZE, SIZE) do |bitmap|
    block = (bitmap.hires.width / SIZE) * (bitmap.hires.height / SIZE)
    bitmap.hires.set_pixel(0, 0, Color.new(200, 100, 50, 255))
    expected = [200, 100, 50, (255.0 / block).round]
    EngineTest.assert_equal(expected, EngineTest.pixel(bitmap, [0, 0]), 'pixel 0, 0')
  end
end

WIDTH = Graphics.width
HEIGHT = Graphics.height
RED = Color.new(255, 0, 0, 255)

def draw_in_viewport(width, height)
  EngineTest.bitmap(WIDTH, HEIGHT, RED) do |bitmap|
    EngineTest.owning(Viewport.new(0, 0, width, height)) do |viewport|
      EngineTest.owning(Sprite.new(viewport)) do |sprite|
        sprite.bitmap = bitmap
        Graphics.update
        yield
      end
    end
  end
end

EngineTest.test('a viewport of the screen size fills the screen') do
  draw_in_viewport(WIDTH, HEIGHT) do
    EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
      screen = snap.hires
      right = screen.width - 4
      bottom = screen.height - 4
      [[4, 4], [right, 4], [4, bottom], [right, bottom]].each do |point|
        EngineTest.assert_pixel(screen, point, [255, 0, 0, 255], "screen #{point.inspect}")
      end
    end
  end
end

EngineTest.test('a fill of the screen size on a larger bitmap stays in its box') do
  draw_in_viewport(SIZE, SIZE) do
    EngineTest.bitmap(WIDTH + SIZE, HEIGHT + SIZE) do |bitmap|
      bitmap.fill_rect(0, 0, WIDTH, HEIGHT, RED)
      EngineTest.assert_pixel(bitmap, [WIDTH - 1, HEIGHT - 1], [255, 0, 0, 255], 'last pixel in the box')
      EngineTest.assert_pixel(bitmap, [WIDTH, HEIGHT], [0, 0, 0, 0], 'first pixel past the box')
    end
  end
end

EngineTest.finish
exit
