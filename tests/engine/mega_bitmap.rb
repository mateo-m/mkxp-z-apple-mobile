# Paged GPU bitmap regression suite.
#
# Adapted from tests/mega-bitmap/mega-bitmap-test.rb in upstream
# mkxp-z (Copyright 2023-2026 Splendide Imaginarius, GPLv2+). The
# upstream suite dumps PNG files for a person to look at, and it
# builds 16383-pixel-wide bitmaps to get past the hardware texture
# limit. This version keeps the operation coverage and asserts the
# result, and it forces GPU paging through the "maxTextureSize" key
# in mkxp.json instead, so every bitmap here stays small enough to
# run on a phone in a few seconds.
#
# Oversized bitmaps split into a shared grid of GPU page textures
# inside C++ and report mega? == false, so every Bitmap operation and
# display consumer must pass with zero PENDs.
#
# Run it with tools/run-engine-tests.sh, or
# point any mkxp-z build at this directory (see README.md).

# The engine runs the scripts named by "preloadScript" only for games
# that boot from Scripts.rxdata, so a customScript suite loads the
# harness itself. __FILE__ is the path from the "customScript" key,
# which makes this work whatever directory the config points at.
unless defined?(EngineTest)
  harness_path = File.join(File.dirname(__FILE__), 'harness.rb')
  eval(File.read(harness_path), TOPLEVEL_BINDING, harness_path) # rubocop:disable Security/Eval
end

RED = Color.new(255, 0, 0, 255)
GREEN = Color.new(0, 255, 0, 255)
BLUE = Color.new(0, 0, 255, 255)
WHITE = Color.new(255, 255, 255, 255)
BLACK = Color.new(0, 0, 0, 255)
CYAN_PIXEL = [0, 255, 255, 255].freeze

RED_PIXEL = [255, 0, 0, 255].freeze
GREEN_PIXEL = [0, 255, 0, 255].freeze
BLUE_PIXEL = [0, 0, 255, 255].freeze
CLEAR_PIXEL = [0, 0, 0, 0].freeze

# The two kinds of bitmap every check runs against. A bitmap wider
# than the texture limit splits into GPU pages (mega? == false), and
# 64 pixels past the limit costs little memory while leaving room to
# test page-seam operations.
Kind = Struct.new(:label, :width, :height, :paged)

PAGE_LIMIT = Bitmap.real_max_size

KINDS = [
  Kind.new('small', 64, 32, false),
  Kind.new('paged', PAGE_LIMIT + 64, 32, true)
].freeze

# Each check registers itself here and then runs once per kind, so
# adding one is a single call and nothing else.
# rubocop:disable Style/MutableConstant -- the checks register into it.
CASES = []
# rubocop:enable Style/MutableConstant

def check(name, &body)
  CASES << [name, body]
end

def last_point(kind)
  [kind.width - 1, kind.height - 1]
end

check('a new bitmap has the size it was asked for') do |kind|
  EngineTest.bitmap(kind.width, kind.height) do |bitmap|
    EngineTest.assert_equal(kind.width, bitmap.width, 'width')
    EngineTest.assert_equal(kind.height, bitmap.height, 'height')
  end
end

# Oversized bitmaps live on the GPU as page textures, never CPU mega
# surfaces, so mega? is always false.
check('mega? is false even past the texture limit') do |kind|
  EngineTest.bitmap(kind.width, kind.height) do |bitmap|
    EngineTest.assert_equal(false, bitmap.mega?, 'mega?')
  end
end

check('a new bitmap starts out transparent') do |kind|
  EngineTest.bitmap(kind.width, kind.height) do |bitmap|
    EngineTest.assert_pixel(bitmap, [0, 0], CLEAR_PIXEL, 'first pixel')
    EngineTest.assert_pixel(bitmap, last_point(kind), CLEAR_PIXEL, 'last pixel')
  end
end

check('fill_rect paints the given rect and nothing else') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    bitmap.fill_rect(8, 8, 16, 16, BLUE)
    EngineTest.assert_pixel(bitmap, [8, 8], BLUE_PIXEL, 'first pixel of the rect')
    EngineTest.assert_pixel(bitmap, [23, 23], BLUE_PIXEL, 'last pixel of the rect')
    EngineTest.assert_pixel(bitmap, [7, 7], RED_PIXEL, 'before the rect')
    EngineTest.assert_pixel(bitmap, [24, 24], RED_PIXEL, 'past the rect')
  end
end

check('clear empties the whole bitmap') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    bitmap.clear
    EngineTest.assert_pixel(bitmap, [0, 0], CLEAR_PIXEL, 'first pixel')
    EngineTest.assert_pixel(bitmap, last_point(kind), CLEAR_PIXEL, 'last pixel')
  end
end

check('clear_rect empties the given rect and nothing else') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    bitmap.clear_rect(8, 8, 16, 16)
    EngineTest.assert_pixel(bitmap, [8, 8], CLEAR_PIXEL, 'inside the cleared rect')
    EngineTest.assert_pixel(bitmap, [7, 7], RED_PIXEL, 'outside the cleared rect')
  end
end

check('gradient_fill_rect runs left to right') do |kind|
  EngineTest.bitmap(kind.width, kind.height) do |bitmap|
    bitmap.gradient_fill_rect(0, 0, kind.width, kind.height, RED, BLUE)
    EngineTest.assert_pixel_near(bitmap, [0, 0], RED_PIXEL, 4, 'left end')
    EngineTest.assert_pixel_near(bitmap, [kind.width - 1, 0], BLUE_PIXEL, 4, 'right end')
  end
end

check('gradient_fill_rect runs top to bottom when asked') do |kind|
  EngineTest.bitmap(kind.width, kind.height) do |bitmap|
    bitmap.gradient_fill_rect(0, 0, kind.width, kind.height, RED, BLUE, true)
    EngineTest.assert_pixel_near(bitmap, [0, 0], RED_PIXEL, 4, 'top end')
    EngineTest.assert_pixel_near(bitmap, [0, kind.height - 1], BLUE_PIXEL, 4, 'bottom end')
  end
end

check('set_pixel and get_pixel agree') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    point = [kind.width - 2, kind.height - 2]
    bitmap.set_pixel(point[0], point[1], GREEN)
    EngineTest.assert_pixel(bitmap, point, GREEN_PIXEL, 'the pixel that was set')
    EngineTest.assert_pixel(bitmap, [point[0] - 1, point[1]], RED_PIXEL, 'its neighbour')
  end
end

# The engine keeps the pixels of set_pixel on the CPU and sends them to
# the texture before the next use of the bitmap. These checks read a copy
# that the GPU made, because get_pixel reads the CPU.
def copied_pixel(bitmap, point)
  EngineTest.bitmap(1, 1) do |copy|
    copy.blt(0, 0, bitmap, Rect.new(point[0], point[1], 1, 1))
    EngineTest.pixel(copy, [0, 0])
  end
end

def assert_copied_pixel(bitmap, point, expected, label)
  EngineTest.assert_equal(expected, copied_pixel(bitmap, point), label)
end

check('blt copies the pixels that set_pixel wrote') do |kind|
  last = last_point(kind)
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    bitmap.get_pixel(0, 0)
    bitmap.set_pixel(0, 0, GREEN)
    bitmap.set_pixel(last[0], last[1], BLUE)
    assert_copied_pixel(bitmap, [0, 0], GREEN_PIXEL, 'first pixel')
    assert_copied_pixel(bitmap, last, BLUE_PIXEL, 'last pixel')
    assert_copied_pixel(bitmap, [1, 1], RED_PIXEL, 'a pixel between them')
  end
end

check('set_pixel on a new bitmap leaves the other pixels clear') do |kind|
  last = last_point(kind)
  EngineTest.bitmap(kind.width, kind.height) do |bitmap|
    bitmap.set_pixel(0, 0, GREEN)
    bitmap.set_pixel(last[0], last[1], BLUE)
    assert_copied_pixel(bitmap, [0, 0], GREEN_PIXEL, 'first pixel')
    assert_copied_pixel(bitmap, last, BLUE_PIXEL, 'last pixel')
    assert_copied_pixel(bitmap, [1, 1], CLEAR_PIXEL, 'a pixel between them')
    EngineTest.assert_pixel(bitmap, [1, 1], CLEAR_PIXEL, 'the same pixel with get_pixel')
  end
end

check('set_pixel keeps what an earlier call drew on a new bitmap') do |kind|
  EngineTest.bitmap(kind.width, kind.height) do |bitmap|
    EngineTest.bitmap(16, 16, RED) { |source| bitmap.blt(4, 4, source, source.rect) }
    bitmap.set_pixel(0, 0, GREEN)
    assert_copied_pixel(bitmap, [4, 4], RED_PIXEL, 'the pixel that blt drew')
    assert_copied_pixel(bitmap, [0, 0], GREEN_PIXEL, 'the pixel that was set')
  end
end

check('set_pixel keeps its place between the calls around it') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    bitmap.get_pixel(0, 0)
    [4, 12, 20].each { |x| bitmap.set_pixel(x, 4, GREEN) }
    bitmap.fill_rect(8, 0, 8, 8, BLUE)
    bitmap.set_pixel(13, 4, GREEN)
    assert_copied_pixel(bitmap, [4, 4], GREEN_PIXEL, 'the pixel before the fill')
    assert_copied_pixel(bitmap, [12, 4], BLUE_PIXEL, 'the pixel under the fill')
    assert_copied_pixel(bitmap, [13, 4], GREEN_PIXEL, 'the pixel after the fill')
    bitmap.get_pixel(0, 0)
    bitmap.set_pixel(4, 4, WHITE)
    bitmap.clear
    assert_copied_pixel(bitmap, [4, 4], CLEAR_PIXEL, 'the pixel before the clear')
  end
end

check('draw_text keeps the pixels that set_pixel wrote') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    bitmap.get_pixel(0, 0)
    bitmap.set_pixel(2, 2, GREEN)
    bitmap.draw_text(0, 0, 60, 28, '      i')
    assert_copied_pixel(bitmap, [2, 2], GREEN_PIXEL, 'the pixel under the text')
  end
end

check('a copy and raw_data have the pixels that set_pixel wrote') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    bitmap.get_pixel(0, 0)
    bitmap.set_pixel(3, 0, GREEN)
    EngineTest.owning(bitmap.clone) do |copy|
      EngineTest.assert_pixel(copy, [3, 0], GREEN_PIXEL, 'the pixel of the copy')
    end
    bitmap.set_pixel(3, 0, BLUE)
    EngineTest.assert_equal(BLUE_PIXEL, bitmap.raw_data[12, 4].unpack('C*'), 'the pixel of raw_data')
  end
end

check('the screen shows the pixels that set_pixel wrote') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    bitmap.get_pixel(0, 0)
    EngineTest.owning(Sprite.new) do |sprite|
      sprite.z = 99_999
      sprite.bitmap = bitmap
      Graphics.update
      bitmap.set_pixel(5, 5, GREEN)
      EngineTest.owning(Graphics.snap_to_bitmap) do |screen|
        EngineTest.assert_pixel(screen, [5, 5], GREEN_PIXEL, 'the pixel on the screen')
        EngineTest.assert_pixel(screen, [6, 5], RED_PIXEL, 'its neighbour')
      end
    end
  end
end

check('set_pixel keeps the color of a pixel that is not opaque') do |kind|
  EngineTest.bitmap(kind.width, kind.height) do |bitmap|
    bitmap.set_pixel(3, 3, Color.new(200, 100, 50, 128))
    bitmap.set_pixel(4, 3, Color.new(200, 100, 50, 0))
    EngineTest.owning(bitmap.clone) do |copy|
      EngineTest.assert_pixel(copy, [3, 3], [200, 100, 50, 128], 'the half transparent pixel')
      EngineTest.assert_pixel(copy, [4, 3], [200, 100, 50, 0], 'the transparent pixel')
    end
  end
end

def assert_set_pixel_keeps_frame(bitmap, frame)
  bitmap.add_frame(frame)
  bitmap.remove_frame(0)
  bitmap.set_pixel(1, 0, BLUE)
  bitmap.set_pixel(3, 0, BLUE)
  assert_copied_pixel(bitmap, [2, 0], RED_PIXEL, 'the pixel between them')
end

def assert_frame_pixel(bitmap, frame, expected)
  EngineTest.owning(bitmap.snap_to_bitmap(frame)) do |copy|
    EngineTest.assert_pixel(copy, [0, 0], expected, "frame #{frame}")
  end
end

check('add_frame takes bitmaps that set_pixel wrote to') do |kind|
  EngineTest.bitmap(kind.width, kind.height) do |bitmap|
    bitmap.set_pixel(0, 0, RED)
    EngineTest.bitmap(kind.width, kind.height) do |frame|
      frame.set_pixel(0, 0, GREEN)
      if kind.paged
        EngineTest.assert_raises('larger than the texture limit', 'add_frame') { bitmap.add_frame(frame) }
      else
        bitmap.add_frame(frame)
        assert_frame_pixel(bitmap, 0, RED_PIXEL)
        assert_frame_pixel(bitmap, 1, GREEN_PIXEL)
        bitmap.remove_frame(0)
        bitmap.set_pixel(1, 0, BLUE)
        bitmap.set_pixel(3, 0, BLUE)
        assert_copied_pixel(bitmap, [0, 0], GREEN_PIXEL, 'the pixel of the frame that stays')
        assert_copied_pixel(bitmap, [1, 0], BLUE_PIXEL, 'the pixel set after remove_frame')
        frame.fill_rect(frame.rect, RED)
        EngineTest.bitmap(kind.width, kind.height) { |empty| assert_set_pixel_keeps_frame(empty, frame) }
      end
    end
  end
end

check('set_pixel keeps its pixels when another thread uses the bitmap next') do |kind|
  uses = [
    proc(&:raw_data),
    proc { |bitmap| bitmap.fill_rect(8, 8, 1, 1, BLUE) }
  ]
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    uses.each_with_index do |use, x|
      bitmap.get_pixel(0, 0)
      bitmap.set_pixel(x, 0, GREEN)
      Thread.new { use.call(bitmap) }.join
      assert_copied_pixel(bitmap, [x, 0], GREEN_PIXEL, "the pixel before use #{x}")
    end
  end
end

# The block gets the bitmap with its set_pixel changes already in the texture, and then without.
def assert_same_after_upload(kind, label)
  uploaded, held = [true, false].map do |upload|
    EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
      yield bitmap, proc { copied_pixel(bitmap, [0, 0]) if upload }
    end
  end
  EngineTest.assert_equal(uploaded, held, label)
end

check('set_pixel keeps its pixel when another thread clears the bitmap next') do |kind|
  assert_same_after_upload(kind, 'the pixel that was set') do |bitmap, upload|
    bitmap.get_pixel(0, 0)
    bitmap.set_pixel(0, 0, GREEN)
    upload.call
    Thread.new { bitmap.clear }.join
    copied_pixel(bitmap, [0, 0])
  end
end

check('set_pixel keeps the other pixels when another thread paints the bitmap next') do |kind|
  points = [[0, 0], [1, 0], [8, 8], last_point(kind)]
  assert_same_after_upload(kind, 'the set pixels and one between them') do |bitmap, upload|
    bitmap.get_pixel(0, 0)
    bitmap.set_pixel(0, 0, Color.new(200, 100, 50, 128))
    bitmap.set_pixel(*(last_point(kind) + [GREEN]))
    upload.call
    Thread.new { HM7::Native.apply_opacity(bitmap, 128) }.join
    bitmap.set_pixel(1, 0, BLUE)
    points.map { |point| copied_pixel(bitmap, point) }
  end
end

check('set_pixel keeps the other pixels when another thread paints a bitmap with a high-res copy') do |kind|
  assert_same_after_upload(kind, 'a pixel between the two') do |bitmap, upload|
    EngineTest.bitmap(kind.width / 2, kind.height / 2, BLUE) do |hires|
      bitmap.get_pixel(0, 0)
      bitmap.hires = hires
      bitmap.set_pixel(5, 5, GREEN)
      upload.call
      Thread.new { HM7::Native.apply_opacity(bitmap, 128) }.join
      bitmap.set_pixel(0, 0, GREEN)
      bitmap.set_pixel(*(last_point(kind) + [GREEN]))
      bitmap.hires = nil
      copied_pixel(bitmap, [8, 8])
    end
  end
end

check('another thread reads the high-res copy after set_pixel') do |kind|
  assert_same_after_upload(kind, 'the picture that the thread made') do |bitmap, upload|
    EngineTest.bitmap(kind.width / 2, kind.height / 2, BLUE) do |hires|
      EngineTest.bitmap(8, 8) do |zoomed|
        bitmap.get_pixel(0, 0)
        bitmap.hires = hires
        bitmap.get_pixel(0, 0)
        zoomed.get_pixel(0, 0)
        bitmap.set_pixel(0, 0, GREEN)
        upload.call
        Thread.new { HM7::Native.apply_zoom(zoomed, bitmap, 0) }.join
        bitmap.hires = nil
        zoomed.raw_data
      end
    end
  end
end

check('get_pixel gives what set_pixel wrote when another thread read and drew in between') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    bitmap.get_pixel(0, 0)
    bitmap.set_pixel(5, 5, GREEN)
    Thread.new do
      HM7::Native.apply_opacity(bitmap, 255)
      bitmap.fill_rect(20, 20, 1, 1, BLUE)
    end.join
    EngineTest.assert_pixel(bitmap, [5, 5], GREEN_PIXEL, 'the pixel that was set')
  end
end

# Graphics.update uploads the pixels while the thread reads them.
check('a thread that reads during Graphics.update brings no old pixels back') do |kind|
  EngineTest.bitmap(kind.width, 480) do |bitmap|
    EngineTest.bitmap(8, 8) do |zoomed|
      20.times do
        bitmap.fill_rect(bitmap.rect, RED)
        bitmap.get_pixel(0, 0)
        bitmap.set_pixel(0, 0, GREEN)
        reader = Thread.new { HM7::Native.apply_zoom(zoomed, bitmap, 0) }
        Graphics.update
        reader.join
        bitmap.fill_rect(bitmap.rect, BLUE)
        bitmap.get_pixel(0, 0)
        bitmap.set_pixel(0, 0, GREEN)
        bitmap.set_pixel(bitmap.width - 1, bitmap.height - 1, GREEN)
        assert_copied_pixel(bitmap, [8, 8], BLUE_PIXEL, 'a pixel between the two')
      end
    end
  end
end

def assert_set_pixel_keeps_others(bitmap, kind)
  last = last_point(kind)
  before = copied_pixel(bitmap, [8, 8])
  bitmap.set_pixel(0, 0, GREEN)
  bitmap.set_pixel(last[0], last[1], GREEN)
  assert_copied_pixel(bitmap, [0, 0], GREEN_PIXEL, 'the pixel that was set')
  assert_copied_pixel(bitmap, [8, 8], before, 'a pixel between the two')
end

# Only on Ruby 1.8 does another thread change the texture: its threads share one OS thread.
check('set_pixel keeps the other pixels when another thread read or cleared the bitmap before') do |kind|
  uses = [proc { |bitmap| bitmap.get_pixel(0, 0) }, proc(&:clear)]
  uses.each do |use|
    EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
      Thread.new { use.call(bitmap) }.join
      assert_set_pixel_keeps_others(bitmap, kind)
    end
  end
end

check('set_pixel keeps the other pixels when another thread painted the bitmap before') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    bitmap.get_pixel(0, 0)
    Thread.new { HM7::Native.apply_opacity(bitmap, 128) }.join
    assert_set_pixel_keeps_others(bitmap, kind)
  end
end

check('set_pixel keeps its pixels when another thread reads a bitmap with a high-res copy') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    EngineTest.bitmap(kind.width / 2, kind.height / 2, BLUE) do |hires|
      bitmap.get_pixel(0, 0)
      bitmap.hires = hires
      bitmap.set_pixel(0, 0, GREEN)
      EngineTest.bitmap(8, 8) do |zoomed|
        Thread.new { HM7::Native.apply_zoom(zoomed, bitmap, 0) }.join
      end
      bitmap.hires = nil
      assert_copied_pixel(bitmap, [0, 0], GREEN_PIXEL, 'the pixel that was set')
    end
  end
end

check('set_pixel keeps the other pixels when the bitmap had a high-res copy before') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    EngineTest.bitmap(kind.width / 2, kind.height / 2, BLUE) do |hires|
      bitmap.hires = hires
      EngineTest.bitmap(8, 8) { |zoomed| HM7::Native.apply_zoom(zoomed, bitmap, 0) }
      bitmap.hires = nil
      assert_set_pixel_keeps_others(bitmap, kind)
    end
  end
end

# The tilemap copies its tileset when it prepares a draw. It is older than
# the tileset, so in the same signal group its slot would run first.
check('a tilemap shows the pixels that set_pixel wrote to its tileset') do |kind|
  EngineTest.owning(Tilemap.new) do |tilemap|
    EngineTest.bitmap(256, kind.paged ? PAGE_LIMIT + 64 : 32, RED) do |tileset|
      tileset.get_pixel(0, 0)
      tilemap.tileset = tileset
      map_data = Table.new(4, 4, 3)
      map_data[0, 0, 0] = 384
      tilemap.map_data = map_data
      tilemap.priorities = Table.new(392)
      Graphics.update
      tileset.set_pixel(16, 16, GREEN)
      EngineTest.owning(Graphics.snap_to_bitmap) do |screen|
        EngineTest.assert_pixel(screen, [16, 16], GREEN_PIXEL, 'the pixel on the screen')
        EngineTest.assert_pixel(screen, [17, 16], RED_PIXEL, 'its neighbour')
      end
    end
  end
end

def each_point_ms(bitmap)
  start = Time.now
  bitmap.height.times { |y| bitmap.width.times { |x| yield x, y } }
  assert_copied_pixel(bitmap, [0, 0], GREEN_PIXEL, 'first pixel')
  (Time.now - start) * 1000
end

# The time is not the same on each computer, so the check compares it with
# the time of get_pixel.
check('set_pixel on each pixel takes less than 8 times as long as get_pixel') do |kind|
  EngineTest.bitmap(kind.width, kind.height, GREEN) do |bitmap|
    read_ms = []
    write_ms = []
    5.times do
      bitmap.get_pixel(0, 0)
      read_ms << each_point_ms(bitmap) { |x, y| bitmap.get_pixel(x, y) }
      bitmap.set_pixel(0, 0, GREEN)
      Thread.new { bitmap.get_pixel(0, 0) }.join
      write_ms << each_point_ms(bitmap) { |x, y| bitmap.set_pixel(x, y, GREEN) }
    end
    read = format('%.1f', read_ms.min)
    write = format('%.1f', write_ms.min)
    EngineTest.info("#{kind.label}_get_pixel_ms", read)
    EngineTest.info("#{kind.label}_set_pixel_ms", write)
    EngineTest.assert(write_ms.min < read_ms.min * 8,
                      "#{write} ms for set_pixel, and #{read} ms for get_pixel")
  end
end

check('raw_data has four bytes per pixel') do |kind|
  EngineTest.bitmap(kind.width, kind.height) do |bitmap|
    expected = kind.width * kind.height * 4
    EngineTest.assert_equal(expected, bitmap.raw_data.size, 'raw_data size')
  end
end

check('raw_data= replaces every pixel') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    EngineTest.bitmap(kind.width, kind.height, GREEN) { |source| bitmap.raw_data = source.raw_data }
    EngineTest.assert_pixel(bitmap, [0, 0], GREEN_PIXEL, 'first pixel')
    EngineTest.assert_pixel(bitmap, last_point(kind), GREEN_PIXEL, 'last pixel')
  end
end

check('blt copies a source rect into place') do |kind|
  EngineTest.bitmap(kind.width, kind.height, GREEN) do |bitmap|
    EngineTest.bitmap(16, 16, RED) { |source| bitmap.blt(4, 4, source, source.rect) }
    EngineTest.assert_pixel(bitmap, [4, 4], RED_PIXEL, 'first copied pixel')
    EngineTest.assert_pixel(bitmap, [19, 19], RED_PIXEL, 'last copied pixel')
    EngineTest.assert_pixel(bitmap, [3, 3], GREEN_PIXEL, 'outside the copy')
  end
end

check('stretch_blt scales a source over the whole bitmap') do |kind|
  EngineTest.bitmap(kind.width, kind.height) do |bitmap|
    EngineTest.bitmap(2, 1) do |source|
      source.set_pixel(0, 0, RED)
      source.set_pixel(1, 0, BLUE)
      bitmap.stretch_blt(bitmap.rect, source, source.rect)
    end
    EngineTest.assert_pixel_near(bitmap, [0, 0], RED_PIXEL, 8, 'left end')
    EngineTest.assert_pixel_near(bitmap, last_point(kind), BLUE_PIXEL, 8, 'right end')
  end
end

check('clone copies the pixels and the mega flag') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    bitmap.fill_rect(0, 0, 4, 4, BLUE)
    EngineTest.owning(bitmap.clone) do |copy|
      EngineTest.assert_equal(bitmap.mega?, copy.mega?, 'mega?')
      EngineTest.assert_pixel(copy, [0, 0], BLUE_PIXEL, 'copied corner')
      EngineTest.assert_pixel(copy, last_point(kind), RED_PIXEL, 'copied far pixel')
    end
  end
end

check('hue_change moves the colours') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    bitmap.hue_change(180)
    # Half a turn from red is cyan. Asserting only that the colour
    # moved would pass for a hue_change that scrambled the pixels.
    EngineTest.assert_pixel_near(bitmap, [0, 0], CYAN_PIXEL, 24, 'half a turn from red')
  end
end

check('blur softens an edge') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    half = kind.width / 2
    middle = kind.height / 2
    bitmap.fill_rect(half, 0, kind.width - half, kind.height, BLUE)
    bitmap.blur
    # Blur must carry colour across the edge, not just disturb it.
    left = EngineTest.pixel(bitmap, [half - 1, middle])
    right = EngineTest.pixel(bitmap, [half, middle])
    EngineTest.assert(left[2] > 0, "blue never reached the red side: #{left.inspect}")
    EngineTest.assert(right[0] > 0, "red never reached the blue side: #{right.inspect}")
    # The far corners stay their own colour, so blur is not a wash.
    EngineTest.assert_pixel(bitmap, [0, middle], RED_PIXEL, 'far left')
    EngineTest.assert_pixel(bitmap, [kind.width - 1, middle], BLUE_PIXEL, 'far right')
  end
end

check('radial_blur changes the pixels') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    bitmap.fill_rect(0, 0, 8, 8, BLUE)
    before = bitmap.raw_data
    bitmap.radial_blur(30, 8)
    EngineTest.refute_equal(before, bitmap.raw_data, 'pixels after radial_blur')
  end
end

check('text_size reports a box for the text') do |kind|
  EngineTest.bitmap(kind.width, kind.height) do |bitmap|
    size = bitmap.text_size('Test')
    EngineTest.assert(size.width > 0, "text_size width was #{size.width}")
    EngineTest.assert(size.height > 0, "text_size height was #{size.height}")
    # A box that does not grow with the text is a stub, not a measure.
    one = bitmap.text_size('T')
    EngineTest.assert(size.width > one.width,
                      "'Test' measured #{size.width}, 'T' measured #{one.width}")
    EngineTest.assert_equal(one.height, size.height, 'height of one line')
  end
end

check('draw_text changes the bitmap') do |kind|
  EngineTest.bitmap(kind.width, kind.height, WHITE) do |bitmap|
    before = bitmap.raw_data
    bitmap.font.color = BLACK
    bitmap.draw_text(0, 0, kind.width, kind.height, 'Test', 1)
    after = bitmap.raw_data
    EngineTest.refute_equal(before, after, 'pixels after draw_text')
    # Black text on white must leave dark bytes behind. Without this
    # the check passes on any change at all, including a stray pixel.
    dark = after.unpack('C*').any? { |byte| byte < 128 }
    EngineTest.assert(dark, 'draw_text left no dark pixel')
  end
end

# Sprite, Plane, and Window each decide for themselves whether they
# accept a mega surface, so a bitmap the engine can draw into is not
# automatically a bitmap the engine can show.
check('a Sprite accepts the bitmap') do |kind|
  EngineTest.bitmap(kind.width, kind.height, RED) do |bitmap|
    EngineTest.owning(Sprite.new) do |sprite|
      sprite.bitmap = bitmap
      Graphics.update
      EngineTest.assert_equal(kind.width, sprite.bitmap.width, 'the width the sprite kept')
      EngineTest.assert(!sprite.disposed?, 'the sprite survived the frame')
      EngineTest.assert(!bitmap.disposed?, 'the bitmap survived the frame')
    end
  end
end

check('a Plane accepts the bitmap') do |kind|
  EngineTest.bitmap(kind.width, kind.height, GREEN) do |bitmap|
    EngineTest.owning(Plane.new) do |plane|
      plane.bitmap = bitmap
      Graphics.update
      EngineTest.assert_equal(kind.width, plane.bitmap.width, 'the width the plane kept')
      EngineTest.assert(!plane.disposed?, 'the plane survived the frame')
      EngineTest.assert(!bitmap.disposed?, 'the bitmap survived the frame')
    end
  end
end

# No Graphics.update for the Window. One with no windowskin has
# nothing to draw, and the check is whether it takes the contents.
check('a Window accepts the bitmap as contents') do |kind|
  EngineTest.bitmap(kind.width, kind.height, BLUE) do |bitmap|
    EngineTest.owning(Window.new) do |window|
      window.width = 200
      window.height = 100
      window.contents = bitmap
      EngineTest.assert_equal(kind.width, window.contents.width, 'the width the window kept')
      EngineTest.assert(!bitmap.disposed?, 'the bitmap survived the assignment')
    end
  end
end

# Seam-specific checks run once on paged bitmaps (crossing PAGE_LIMIT).
# rubocop:disable Style/MutableConstant -- the checks register into it.
PAGED_CASES = []
# rubocop:enable Style/MutableConstant

def check_paged(name, &body)
  PAGED_CASES << [name, body]
end

check_paged('blur carries colour across the page seam') do
  EngineTest.bitmap(PAGE_LIMIT + 64, 32, RED) do |bitmap|
    bitmap.fill_rect(PAGE_LIMIT, 0, 64, 32, BLUE)
    bitmap.blur
    left = EngineTest.pixel(bitmap, [PAGE_LIMIT - 1, 16])
    right = EngineTest.pixel(bitmap, [PAGE_LIMIT, 16])
    EngineTest.assert(left[2] > 0, "blue did not cross seam left: #{left.inspect}")
    EngineTest.assert(right[0] > 0, "red did not cross seam right: #{right.inspect}")
  end
end

check_paged('radial_blur interpolates across the page seam') do
  EngineTest.bitmap(PAGE_LIMIT + 64, 64, RED) do |bitmap|
    bitmap.fill_rect(PAGE_LIMIT, 0, 64, 64, BLUE)
    bitmap.radial_blur(2, 2)
    seam = EngineTest.pixel(bitmap, [PAGE_LIMIT, 32])
    EngineTest.assert(seam[0] > 15 && seam[2] > 150,
                      "radial_blur clamped at page seam: #{seam.inspect}")
  end
end

check_paged('stretch_blt blends, flips, and self-blits across the page seam') do
  EngineTest.bitmap(PAGE_LIMIT + 64, 32, RED) do |dst|
    EngineTest.bitmap(32, 16, Color.new(0, 0, 255, 128)) do |src|
      dst.stretch_blt(Rect.new(PAGE_LIMIT - 16, 4, 32, 16), src, src.rect)
    end
    left = EngineTest.pixel(dst, [PAGE_LIMIT - 1, 10])
    right = EngineTest.pixel(dst, [PAGE_LIMIT, 10])
    EngineTest.assert(left[0] > 80 && left[2] > 80, "left of seam not blended: #{left.inspect}")
    EngineTest.assert(right[0] > 80 && right[2] > 80, "right of seam not blended: #{right.inspect}")

    # Self-blit across the seam without corrupting overlapping pixels.
    dst.fill_rect(PAGE_LIMIT - 16, 0, 16, 16, GREEN)
    dst.fill_rect(PAGE_LIMIT, 0, 16, 16, BLUE)
    dst.blt(PAGE_LIMIT - 8, 0, dst, Rect.new(PAGE_LIMIT - 16, 0, 32, 16))
    EngineTest.assert_pixel(dst, [PAGE_LIMIT - 8, 8], GREEN_PIXEL, 'self-blit green side')
    EngineTest.assert_pixel(dst, [PAGE_LIMIT + 8, 8], BLUE_PIXEL, 'self-blit blue side')

    # Horizontal flip via negative dest width across the seam.
    EngineTest.bitmap(16, 8) do |strip|
      strip.fill_rect(0, 0, 8, 8, GREEN)
      strip.fill_rect(8, 0, 8, 8, BLUE)
      dst.stretch_blt(Rect.new(PAGE_LIMIT + 8, 20, -16, 8), strip, strip.rect)
    end
    EngineTest.assert_pixel(dst, [PAGE_LIMIT - 4, 24], BLUE_PIXEL, 'flipped left of seam')
    EngineTest.assert_pixel(dst, [PAGE_LIMIT + 4, 24], GREEN_PIXEL, 'flipped right of seam')

    # Horizontal flip via negative source width across a paged source seam.
    dst.fill_rect(PAGE_LIMIT - 16, 0, 16, 16, GREEN)
    dst.fill_rect(PAGE_LIMIT, 0, 16, 16, BLUE)
    EngineTest.bitmap(32, 16) do |flipped|
      flipped.stretch_blt(flipped.rect, dst, Rect.new(PAGE_LIMIT + 16, 0, -32, 16))
      EngineTest.assert_pixel(flipped, [4, 8], BLUE_PIXEL, 'neg-src-w flipped left')
      EngineTest.assert_pixel(flipped, [24, 8], GREEN_PIXEL, 'neg-src-w flipped right')
    end
  end
end

check_paged('Sprite draws single-page, cross-page, mirrored, and bush_depth') do
  EngineTest.bitmap(PAGE_LIMIT + 64, 64) do |sheet|
    sheet.fill_rect(PAGE_LIMIT - 32, 0, 32, 64, RED)
    sheet.fill_rect(PAGE_LIMIT, 0, 32, 64, BLUE)
    sheet.fill_rect(PAGE_LIMIT + 32, 0, 32, 64, GREEN)

    EngineTest.owning(Sprite.new) do |sprite|
      sprite.bitmap = sheet
      # 1. Single-page fast path on page 1.
      sprite.src_rect.set(PAGE_LIMIT + 32, 0, 32, 32)
      sprite.x = 16
      sprite.y = 16
      Graphics.update
      EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
        EngineTest.assert_pixel(snap, [24, 24], GREEN_PIXEL, 'single-page tile on page 1')
      end

      # 2. Cross-page rect spanning pages 0 and 1.
      sprite.src_rect.set(PAGE_LIMIT - 16, 0, 32, 32)
      Graphics.update
      EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
        EngineTest.assert_pixel(snap, [20, 24], RED_PIXEL, 'cross-page left half')
        EngineTest.assert_pixel(snap, [40, 24], BLUE_PIXEL, 'cross-page right half')
      end

      # 3. Mirrored cross-page rect swaps left and right halves.
      sprite.mirror = true
      Graphics.update
      EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
        EngineTest.assert_pixel(snap, [20, 24], BLUE_PIXEL, 'mirrored cross-page left half')
        EngineTest.assert_pixel(snap, [40, 24], RED_PIXEL, 'mirrored cross-page right half')
      end

      # 4. Bush depth on page 1 dims the bottom half.
      sprite.mirror = false
      sprite.src_rect.set(PAGE_LIMIT + 32, 0, 32, 32)
      sprite.bush_depth = 16
      sprite.bush_opacity = 64
      Graphics.update
      EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
        top_px = EngineTest.pixel(snap, [24, 20])
        bot_px = EngineTest.pixel(snap, [24, 42])
        EngineTest.assert(top_px[1] > 200, "top of bush sprite not green: #{top_px.inspect}")
        EngineTest.assert(bot_px[1] < 120, "bottom of bush sprite not dimmed: #{bot_px.inspect}")
      end
    end
  end
end

check_paged('Plane scrolls across a page seam') do
  EngineTest.bitmap(PAGE_LIMIT + 64, 64, RED) do |bitmap|
    bitmap.fill_rect(PAGE_LIMIT, 0, 64, 64, BLUE)
    EngineTest.owning(Plane.new) do |plane|
      plane.bitmap = bitmap
      plane.ox = PAGE_LIMIT - 32
      Graphics.update
      EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
        EngineTest.assert_pixel(snap, [16, 16], RED_PIXEL, 'plane left of seam')
        EngineTest.assert_pixel(snap, [48, 16], BLUE_PIXEL, 'plane right of seam')
      end

      # Negative zoom flips the paged plane horizontally across the seam.
      plane.zoom_x = -1.0
      plane.ox = 32
      Graphics.update
      EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
        EngineTest.assert_pixel(snap, [16, 16], BLUE_PIXEL, 'neg-zoom plane page 1')
        EngineTest.assert_pixel(snap, [48, 16], RED_PIXEL, 'neg-zoom plane page 0')
      end
    end
  end
end

check_paged('Sprite maps full-bitmap pattern coords and paged pattern pages') do
  EngineTest.bitmap(PAGE_LIMIT + 64, 32, WHITE) do |sheet|
    EngineTest.bitmap(64, 32) do |pat|
      pat.fill_rect(0, 0, 32, 32, RED)
      pat.fill_rect(32, 0, 32, 32, BLUE)
      EngineTest.owning(Sprite.new) do |sprite|
        sprite.bitmap = sheet
        sprite.pattern = pat
        sprite.pattern_tile = false
        sprite.pattern_opacity = 255
        sprite.src_rect.set(PAGE_LIMIT + 16, 0, 32, 32)
        sprite.x = 16
        sprite.y = 16
        Graphics.update
        EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
          EngineTest.assert_pixel(snap, [32, 32], BLUE_PIXEL, 'non-tiled pattern on page 1')
        end
      end
    end
  end

  EngineTest.bitmap(64, 32, WHITE) do |base|
    EngineTest.bitmap(PAGE_LIMIT * 2, 32, RED) do |paged_pat|
      paged_pat.fill_rect(PAGE_LIMIT, 0, PAGE_LIMIT, 32, GREEN)
      EngineTest.owning(Sprite.new) do |sprite|
        sprite.bitmap = base
        sprite.pattern = paged_pat
        sprite.pattern_tile = false
        sprite.pattern_opacity = 255
        sprite.x = 16
        sprite.y = 16
        Graphics.update
        EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
          EngineTest.assert_pixel(snap, [24, 32], RED_PIXEL, 'paged pattern page 0')
          EngineTest.assert_pixel(snap, [64, 32], GREEN_PIXEL, 'paged pattern page 1')
        end
      end
    end
  end
end

check_paged('Sprite, Plane, and Window render a paged hires backing on a lores bitmap') do
  lores_w = (PAGE_LIMIT / 2) + 32
  hires_w = lores_w * 2
  EngineTest.bitmap(lores_w, 32, RED) do |lores|
    EngineTest.bitmap(hires_w, 64, RED) do |hires|
      hires.fill_rect(PAGE_LIMIT, 0, hires_w - PAGE_LIMIT, 64, BLUE)
      lores.hires = hires

      EngineTest.owning(Sprite.new) do |sprite|
        sprite.bitmap = lores
        sprite.src_rect.set((PAGE_LIMIT / 2) - 16, 0, 32, 32)
        sprite.x = 16
        sprite.y = 16
        Graphics.update
        EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
          EngineTest.assert_pixel(snap, [20, 32], RED_PIXEL, 'hires paged sprite left')
          EngineTest.assert_pixel(snap, [40, 32], BLUE_PIXEL, 'hires paged sprite right')
        end
      end

      EngineTest.owning(Plane.new) do |plane|
        plane.bitmap = lores
        plane.ox = (PAGE_LIMIT / 2) - 16
        Graphics.update
        EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
          EngineTest.assert_pixel(snap, [8, 16], RED_PIXEL, 'hires paged plane left')
          EngineTest.assert_pixel(snap, [24, 16], BLUE_PIXEL, 'hires paged plane right')
        end
      end

      EngineTest.owning(Window.new) do |window|
        window.x = 0
        window.y = 0
        window.width = 96
        window.height = 64
        window.contents = lores
        window.ox = (PAGE_LIMIT / 2) - 16
        Graphics.update
        EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
          EngineTest.assert_pixel(snap, [16 + 8, 16 + 16], RED_PIXEL, 'hires paged window left')
          EngineTest.assert_pixel(snap, [16 + 24, 16 + 16], BLUE_PIXEL, 'hires paged window right')
        end
      end
    end
  end
  GC.start
end

check_paged('replacing Bitmap#hires refreshes Sprite pages and clears TexPool aliases') do
  EngineTest.bitmap(64, 32, RED) do |lores|
    EngineTest.bitmap((PAGE_LIMIT * 2) + 512, 32, RED) do |hires3|
      hires3.fill_rect(PAGE_LIMIT * 2, 0, 512, 32, BLUE)
      lores.hires = hires3
      EngineTest.owning(Sprite.new) do |sprite|
        sprite.bitmap = lores
        sprite.src_rect.set(60, 0, 4, 32)
        sprite.x = 16
        sprite.y = 16
        Graphics.update
        EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
          EngineTest.assert_pixel(snap, [18, 24], BLUE_PIXEL, '3-page hires sprite page 2')
        end

        EngineTest.bitmap(PAGE_LIMIT + 64, 32, GREEN) do |hires2|
          lores.hires = hires2
          Graphics.update
          EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
            EngineTest.assert_pixel(snap, [18, 24], GREEN_PIXEL, 'replaced 2-page hires sprite')
          end
        end
      end
    end
  end

  EngineTest.bitmap(48, 48, RED) do |lores|
    EngineTest.bitmap(96, 96, BLUE) do |hires|
      lores.hires = hires
    end
  end
  GC.start

  EngineTest.bitmap(48, 48, GREEN) do |reused|
    EngineTest.bitmap(48, 48) do |dst|
      dst.blt(0, 0, reused, reused.rect)
      EngineTest.assert_pixel(dst, [24, 24], GREEN_PIXEL, 'reused TexPool bitmap clears selfHires')
    end
  end
end

check_paged('Window draws paged contents scrolled across a page seam') do
  EngineTest.bitmap(PAGE_LIMIT + 64, 64, RED) do |contents|
    contents.fill_rect(PAGE_LIMIT, 0, 64, 64, BLUE)
    EngineTest.owning(Window.new) do |window|
      window.x = 0
      window.y = 0
      window.width = 128
      window.height = 96
      window.contents = contents
      window.ox = PAGE_LIMIT - 32
      Graphics.update
      EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
        EngineTest.assert_pixel(snap, [16 + 16, 16 + 16], RED_PIXEL, 'window contents left of seam')
        EngineTest.assert_pixel(snap, [16 + 48, 16 + 16], BLUE_PIXEL, 'window contents right of seam')
      end
    end
  end
end

check_paged('Tilemap draws tiles from pages 0 and 1 of a tall paged tileset') do
  tileset_h = PAGE_LIMIT + 128
  EngineTest.bitmap(256, tileset_h) do |tileset|
    # Tile 384 is at (0, 0) on page 0.
    tileset.fill_rect(0, 0, 32, 32, RED)
    # First tile row on page 1: row = PAGE_LIMIT / 32, tile id = 384 + row * 8.
    page1_row = PAGE_LIMIT / 32
    tileset.fill_rect(0, page1_row * 32, 32, 32, GREEN)

    EngineTest.owning(Tilemap.new) do |tilemap|
      tilemap.tileset = tileset
      map_data = Table.new(4, 4, 3)
      map_data[0, 0, 0] = 384
      map_data[1, 0, 0] = 384 + (page1_row * 8)
      tilemap.map_data = map_data
      tilemap.priorities = Table.new(384 + ((page1_row + 4) * 8))
      Graphics.update
      EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
        EngineTest.assert_pixel(snap, [16, 16], RED_PIXEL, 'tile from page 0')
        EngineTest.assert_pixel(snap, [48, 16], GREEN_PIXEL, 'tile from page 1')
      end
    end
  end
end

check_paged('Tilemap draws directly from pages when tileset exceeds atlas capacity') do
  tileset_h = PAGE_LIMIT <= 4096 ? ((PAGE_LIMIT * PAGE_LIMIT) / 256) + 256 : PAGE_LIMIT + 128
  EngineTest.bitmap(256, tileset_h) do |tileset|
    last_row = (tileset_h / 32) - 1
    tileset.fill_rect(0, 0, 32, 32, RED)
    tileset.fill_rect(0, 30 * 32, 32, 32, RED)
    tileset.fill_rect(0, last_row * 32, 32, 32, BLUE)
    tileset.fill_rect(32, last_row * 32, 32, 32, GREEN)

    EngineTest.owning(Tilemap.new) do |tilemap|
      tilemap.tileset = tileset
      high_y_tile = 384 + (30 * 8)
      ground_far = 384 + (last_row * 8)
      zlayer_far = ground_far + 1
      map_data = Table.new(4, 4, 3)
      map_data[0, 0, 0] = 384
      map_data[1, 0, 0] = ground_far
      map_data[2, 0, 0] = zlayer_far
      map_data[3, 0, 0] = high_y_tile
      tilemap.map_data = map_data
      priorities = Table.new(zlayer_far + 8)
      priorities[zlayer_far] = 1
      tilemap.priorities = priorities
      Graphics.update
      EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
        EngineTest.assert_pixel(snap, [16, 16], RED_PIXEL, 'direct page 0 tile')
        EngineTest.assert_pixel(snap, [48, 16], BLUE_PIXEL, 'direct far-page ground tile')
        EngineTest.assert_pixel(snap, [80, 16], GREEN_PIXEL, 'direct far-page zlayer tile')
      end

      tilemap.ox = 16
      tilemap.tone = Tone.new(0, 255, 0, 0)
      Graphics.update
      EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
        EngineTest.assert_pixel(snap, [96, 16], [255, 255, 0, 255], 'direct effect tile at y >= 928')
      end

      EngineTest.bitmap(64, 32, GREEN) do |pbm|
        pbm.fill_rect(32, 0, 32, 32, BLUE)
        EngineTest.owning(Plane.new) do |plane|
          plane.bitmap = pbm
          plane.z = 200
          plane.tone = Tone.new(1, 0, 0, 0)
          Graphics.update
          EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
            EngineTest.assert_pixel(snap, [24, 16], [1, 255, 0, 255], 'plane not shifted by tilemap')
          end
        end
      end
    end
  end
end

check_paged('Window renders paged hires windowskin across pages') do
  hires_w = PAGE_LIMIT * 3
  EngineTest.bitmap(192, 128) do |skin|
    skin.fill_rect(0, 0, 192, 128, BLUE)
    EngineTest.bitmap(hires_w, 128) do |hires|
      hires.fill_rect(0, 0, PAGE_LIMIT, 128, RED)
      hires.fill_rect(PAGE_LIMIT, 0, PAGE_LIMIT, 128, GREEN)
      hires.fill_rect(PAGE_LIMIT * 2, 0, PAGE_LIMIT, 128, BLUE)
      skin.hires = hires

      EngineTest.owning(Window.new) do |win|
        win.windowskin = skin
        win.x = 0
        win.y = 0
        win.width = 261
        win.height = 128
        win.opacity = 255
        win.back_opacity = 255
        Graphics.update
        EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
          EngineTest.assert_pixel(snap, [64, 64], RED_PIXEL, 'hires skin bg on page 0')
          EngineTest.assert_pixel(snap, [196, 64], GREEN_PIXEL, 'hires skin bg on page 1')
          EngineTest.assert_pixel(snap, [4, 4], BLUE_PIXEL, 'hires skin border on page 2')
          seam_px = EngineTest.pixel(snap, [130, 64])
          EngineTest.assert(
            seam_px[0].between?(90, 165) && seam_px[1].between?(90, 165),
            "hires skin bg blends across page seam: #{seam_px.inspect}"
          )
        end

        win.opacity = 200
        Graphics.update
        EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
          seam_px = EngineTest.pixel(snap, [130, 64])
          EngineTest.assert(
            seam_px[0].between?(70, 140) && seam_px[1].between?(70, 140),
            "hires skin baseTex blends across page seam: #{seam_px.inspect}"
          )
        end
      end
    end
  end
end

check_paged('Tilemap animates paged autotile beyond eight frames') do
  far_frame = (PAGE_LIMIT / 96) + 2
  at_w = (far_frame + 2) * 96
  EngineTest.bitmap(256, 32) do |tileset|
    EngineTest.bitmap(at_w, 128) do |autotile|
      autotile.fill_rect(0, 0, 96, 128, RED)
      autotile.fill_rect(far_frame * 96, 0, 96, 128, GREEN)

      EngineTest.owning(Tilemap.new) do |tilemap|
        tilemap.tileset = tileset
        tilemap.autotiles[0] = autotile
        map_data = Table.new(4, 4, 3)
        map_data[0, 0, 0] = 48
        tilemap.map_data = map_data
        tilemap.priorities = Table.new(392)
        Graphics.update
        EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
          EngineTest.assert_pixel(snap, [16, 16], RED_PIXEL, 'paged autotile frame 0')
        end

        (far_frame * 15).times { tilemap.update }
        Graphics.update
        EngineTest.owning(Graphics.snap_to_bitmap) do |snap|
          EngineTest.assert_pixel(snap, [16, 16], GREEN_PIXEL, 'paged autotile far frame on page 1')
        end
      end
    end
  end
end

check_paged('bitmap past real_max_size renders without mega?') do
  tall_h = Bitmap.real_max_size + 64
  EngineTest.bitmap(32, tall_h) do |bitmap|
    EngineTest.assert_equal(false, bitmap.mega?, 'mega? past real_max_size')
    bitmap.fill_rect(0, tall_h - 32, 32, 32, GREEN)
    EngineTest.assert_pixel(bitmap, [16, tall_h - 16], GREEN_PIXEL, 'pixel past real_max_size')
  end
end

# TileWrap in Pokemon Essentials 19 wraps a tileset only when it is
# mega?, but moves every tile past max_size to its wrapped position.
check_paged('a tile past the page limit draws through the Essentials tileset wrap') do
  tile = Rect.new(0, PAGE_LIMIT + 32, 32, 32)
  EngineTest.bitmap(256, PAGE_LIMIT + 64) do |tileset|
    tileset.fill_rect(tile, GREEN)
    EngineTest.assert_equal(false, tileset.mega?, 'mega? of the tileset')
    max = (Bitmap.max_size / 1024) * 1024
    source = if tile.y + tile.width < max
               tile
             else
               Rect.new((tile.y / max) * 256, tile.y % max, 32, 32)
             end
    EngineTest.bitmap(32, 32) do |layer|
      layer.blt(0, 0, tileset, source)
      EngineTest.assert_pixel(layer, [16, 16], GREEN_PIXEL, 'ground tile')
    end
  end
end

# The files in Graphics/Gif fit the limit of 2048 in mkxp.json.
def gif_copy(name)
  EngineTest.owning(Bitmap.new("Graphics/Gif/#{name}")) do |gif|
    EngineTest.bitmap(gif.width, gif.height) do |copy|
      copy.blt(0, 0, gif, gif.rect)
      yield gif, copy
    end
  end
end

check_paged('a still GIF past the page limit loads') do
  gif_copy('still_past_limit.gif') do |gif, copy|
    EngineTest.assert_equal([8, 2112], [gif.width, gif.height], 'size')
    EngineTest.assert_pixel(copy, [4, 2047], RED_PIXEL, 'last row of the first page')
    EngineTest.assert_pixel(copy, [4, 2048], BLUE_PIXEL, 'first row of the second page')
    EngineTest.assert_equal(0, EngineTest.pixel(copy, [0, 2048])[3], 'alpha of the clear column')
  end
end

check_paged('a still GIF as wide as the page limit loads') do
  gif_copy('still_at_limit.gif') do |gif, copy|
    EngineTest.assert_equal([2048, 8], [gif.width, gif.height], 'size')
    EngineTest.assert_pixel(copy, [2046, 4], RED_PIXEL, 'pixel 2046')
    EngineTest.assert_pixel(copy, [2047, 4], BLUE_PIXEL, 'last pixel')
  end
end

check_paged('an animated GIF as wide as the page limit loads') do
  gif_copy('animated_at_limit.gif') do |gif, copy|
    EngineTest.assert_equal([2048, 2], [gif.width, gif.frame_count], 'width and frames')
    EngineTest.assert_pixel(copy, [2047, 4], RED_PIXEL, 'last pixel')
  end
end

EngineTest.suite('mega-bitmap', (KINDS.size * CASES.size) + PAGED_CASES.size)
EngineTest.pending_allowed = false

KINDS.each do |kind|
  EngineTest.info("#{kind.label}_size", "#{kind.width}x#{kind.height}")
  CASES.each do |name, body|
    EngineTest.test("#{kind.label}: #{name}") { body.call(kind) }
  end
end

PAGED_CASES.each do |name, body|
  EngineTest.test("paged seam: #{name}", &body)
end

EngineTest.finish
exit
