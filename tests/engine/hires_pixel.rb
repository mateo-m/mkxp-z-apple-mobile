# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# With enableHires, get_pixel on a bitmap reads its high-res copy. It
# must give the values that RPG Maker gives: a fully clear pixel keeps
# its color, and a pixel outside the bitmap is 0, 0, 0, 0. The screen
# has more pixels than the game asks for, so a clip box covers more
# pixels on the screen than on a bitmap. raw_data, to_file and the
# Mode 7 code work on the pixels that the player sees. Run it with
# high-res on, at both texture scales:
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

EngineTest.suite('hires-pixel', 20)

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

def raw_pixel(bitmap, x, y)
  bitmap.raw_data[((y * bitmap.width) + x) * 4, 4].unpack('C4')
end

# A bitmap that got its picture from a blt. The engine draws a blt on
# the high-res copy only.
def drawn_bitmap
  EngineTest.bitmap(SIZE, SIZE, RED) do |source|
    EngineTest.bitmap(SIZE, SIZE) do |bitmap|
      bitmap.blt(0, 0, source, source.rect)
      yield bitmap
    end
  end
end

def red_screen(&block)
  draw_in_viewport(WIDTH, HEIGHT) do
    EngineTest.owning(Graphics.snap_to_bitmap, &block)
  end
end

def saved_copy(bitmap, &block)
  path = 'hires_pixel_out.png'
  bitmap.to_file(path)
  begin
    EngineTest.owning(Bitmap.new(path), &block)
  ensure
    File.delete(path)
  end
end

EngineTest.test('raw_data reads what blt drew') do
  drawn_bitmap do |bitmap|
    EngineTest.assert_equal([255, 0, 0, 255], raw_pixel(bitmap, 5, 5), 'pixel 5, 5')
  end
end

EngineTest.test('raw_data reads what hue_change drew') do
  EngineTest.bitmap(SIZE, SIZE, RED) do |bitmap|
    bitmap.hue_change(120)
    EngineTest.assert_equal([0, 255, 0, 255], raw_pixel(bitmap, 5, 5), 'pixel 5, 5')
  end
end

EngineTest.test('raw_data reads a picture of the screen') do
  red_screen do |snap|
    EngineTest.assert_equal(WIDTH * HEIGHT * 4, snap.raw_data.size, 'bytes')
    [[0, 0], [WIDTH - 1, HEIGHT - 1]].each do |x, y|
      EngineTest.assert_equal([255, 0, 0, 255], raw_pixel(snap, x, y), "pixel #{x}, #{y}")
    end
  end
end

EngineTest.test('raw_data= changes the picture that blt copies') do
  EngineTest.bitmap(SIZE, SIZE) do |bitmap|
    bitmap.raw_data = ([0, 0, 255, 255].pack('C4') * (SIZE * SIZE / 2)) +
                      ([0, 255, 0, 255].pack('C4') * (SIZE * SIZE / 2))
    EngineTest.bitmap(SIZE, SIZE) do |copy|
      copy.blt(0, 0, bitmap, bitmap.rect)
      EngineTest.assert_pixel(copy, [5, 0], [0, 0, 255, 255], 'top')
      EngineTest.assert_pixel(copy, [5, SIZE - 1], [0, 255, 0, 255], 'bottom')
    end
  end
end

EngineTest.test('to_file saves what blt drew') do
  drawn_bitmap do |bitmap|
    saved_copy(bitmap) do |copy|
      EngineTest.assert_equal([SIZE, SIZE], [copy.width, copy.height], 'size')
      EngineTest.assert_pixel(copy, [5, 5], [255, 0, 0, 255], 'pixel 5, 5')
    end
  end
end

EngineTest.test('to_file saves a picture of the screen') do
  red_screen do |snap|
    saved_copy(snap) do |copy|
      EngineTest.assert_equal([WIDTH, HEIGHT], [copy.width, copy.height], 'size')
      EngineTest.assert_pixel(copy, [WIDTH - 1, HEIGHT - 1], [255, 0, 0, 255], 'last pixel')
    end
  end
end

EngineTest.test('a native Mode 7 write changes the picture that blt copies') do
  drawn_bitmap do |bitmap|
    HM7::Native.apply_opacity(bitmap, 128)
    EngineTest.bitmap(SIZE, SIZE) do |copy|
      copy.blt(0, 0, bitmap, bitmap.rect)
      EngineTest.assert_equal(128, copy.get_pixel(5, 5).alpha.round, 'alpha of pixel 5, 5')
    end
  end
end

EngineTest.test('a clone has what blt drew') do
  drawn_bitmap do |bitmap|
    EngineTest.owning(bitmap.clone) do |copy|
      EngineTest.assert_equal([255, 0, 0, 255], raw_pixel(copy, 5, 5), 'raw pixel 5, 5')
      EngineTest.assert_pixel(copy, [5, 5], [255, 0, 0, 255], 'pixel 5, 5')
    end
  end
end

# With this smoothing, a frame comes from the texture of the high-res copy.
EngineTest.test('add_frame takes the pixels that set_pixel wrote') do
  smooth_scaling = Graphics.smooth_scaling
  begin
    Graphics.smooth_scaling = 2
    EngineTest.bitmap(SIZE, SIZE) do |bitmap|
      EngineTest.bitmap(SIZE, SIZE) do |frame|
        SIZE.times { |y| SIZE.times { |x| frame.set_pixel(x, y, RED) } }
        bitmap.add_frame(frame)
      end
      EngineTest.owning(bitmap.snap_to_bitmap(1)) do |copy|
        EngineTest.assert_pixel(copy, [5, 5], [255, 0, 0, 255], 'pixel 5, 5')
      end
    end
  ensure
    Graphics.smooth_scaling = smooth_scaling
  end
end

EngineTest.test('a bitmap keeps its text when another thread uses it as a frame') do
  EngineTest.bitmap(64, SIZE, RED) do |frame|
    frame.draw_text(0, 0, 64, SIZE, 'Hey')
    EngineTest.bitmap(64, SIZE) do |bitmap|
      Thread.new { bitmap.add_frame(frame) }.join
      EngineTest.bitmap(64, SIZE) do |copy|
        copy.blt(0, 0, frame, frame.rect)
        text = copy.raw_data.unpack('C*').each_slice(4).reject { |pixel| pixel == [255, 0, 0, 255] }
        EngineTest.assert(text.size > 20, "the text has #{text.size} pixels")
      end
    end
  end
end

# These two fail only when textureScalingFactor is not a whole number, such as 1.5.
EngineTest.test('raw_data uses the last column of the high-res copy') do
  EngineTest.bitmap(SIZE, SIZE) do |bitmap|
    hires = bitmap.hires
    hires.fill_rect(hires.width - 1, 0, 1, hires.height, RED)
    pixel = raw_pixel(bitmap, SIZE - 1, SIZE - 1)
    EngineTest.assert_equal([255, 0, 0], pixel[0, 3], 'color of the last pixel')
    EngineTest.refute_equal(0, pixel[3], 'alpha of the last pixel')
  end
end

EngineTest.test('set_pixel leaves no gap in the high-res copy') do
  EngineTest.bitmap(SIZE, SIZE) do |bitmap|
    SIZE.times { |y| SIZE.times { |x| bitmap.set_pixel(x, y, RED) } }
    hires = bitmap.hires
    clear = hires.raw_data.unpack('C*').each_slice(4).select { |pixel| pixel[3].zero? }
    EngineTest.assert_equal(0, clear.size, 'clear pixels')
  end
end

# Fails only at a texture scale below 1, such as 0.5.
EngineTest.test('set_pixel outside the bitmap changes nothing') do
  EngineTest.bitmap(SIZE, SIZE) do |bitmap|
    bitmap.set_pixel(-1, 0, RED)
    EngineTest.assert_equal([0, 0, 0, 0], EngineTest.pixel(bitmap, [0, 0]), 'pixel 0, 0')
  end
end

EngineTest.finish
exit
