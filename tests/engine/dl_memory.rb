# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Hime's full keyboard script (LonaRPG) keeps the key states in
# `DL::CPtr.new(DL.malloc(256), 256)` and passes `ptr.to_i` to
# GetKeyboardState. RtlMoveMemory reads that memory, and the pixels of
# bitmaps.
#
#   tools/run-engine-tests.sh --suite dl_memory.rb --ruby 19
#
# This file must parse on Ruby 1.8, 1.9 and 3.1.

unless defined?(EngineTest)
  harness_path = File.join(File.dirname(__FILE__), 'harness.rb')
  eval(File.read(harness_path), TOPLEVEL_BINDING, harness_path) # rubocop:disable Security/Eval
end

EngineTest.suite('dl-memory', 16)

EngineTest.load_preloads(%w[windows_fs platform_compat win32_wrap])

EngineTest.test('two DL.malloc calls give two addresses') do
  EngineTest.refute_equal(DL.malloc(4), DL.malloc(4), 'second address')
end

# Windows DL reads a signed char, so 0xff reads back as -1.
EngineTest.test('a DL::CPtr keeps the bytes of its address') do
  address = DL.malloc(4)
  DL::CPtr.new(address, 4)[2] = 0x1ff
  EngineTest.assert_equal([0, 0, -1, 0], (0...4).map { |i| DL::CPtr.new(address)[i] }, 'bytes')
end

EngineTest.test('an address that DL.malloc did not give reads as 0') do
  EngineTest.assert_equal(0, DL::CPtr.new(0x1234)[0], 'byte')
end

EngineTest.test('GetKeyboardState writes to the address of a DL::CPtr') do
  state = DL::CPtr.new(DL.malloc(256), 256)
  256.times { |i| state[i] = 0xff }
  result = Win32API.new('user32.dll', 'GetKeyboardState', 'I', 'I').call(state.to_i)
  EngineTest.assert_equal(1, result, 'GetKeyboardState result')
  # No key is down in the test host.
  EngineTest.assert_equal(0, state[0x41], 'state of the A key')
  EngineTest.assert_equal(0, state[0x07], 'state of a key with no mapping')
end

EngineTest.test('GetKeyboardState writes to a String buffer') do
  buffer = "\xff" * 256
  result = Win32API.new('user32.dll', 'GetKeyboardState', 'P', 'I').call(buffer)
  EngineTest.assert_equal(1, result, 'GetKeyboardState result')
  EngineTest.assert_equal(0, buffer.unpack('C*')[0x41], 'state of the A key')
end

EngineTest.test('RtlMoveMemory reads the memory of DL.malloc') do
  address = DL.malloc(4)
  DL::CPtr.new(address, 4)[1] = 7
  buffer = "\xff" * 4
  Win32API.new('kernel32.dll', 'RtlMoveMemory', 'PII', 'V').call(buffer, address, 4)
  EngineTest.assert_equal([0, 7, 0, 0], buffer.unpack('C*'), 'bytes')
end

# In UTF-8, the bytes 0xC3 0xA9 are one character.
EngineTest.test('RtlMoveMemory reads one byte of a UTF-8 character') do
  address = DL.malloc(2)
  pointer = DL::CPtr.new(address, 2)
  pointer[0] = 0xC3
  pointer[1] = 0xA9
  buffer = "\0" * 2
  Win32API.new('kernel32.dll', 'RtlMoveMemory', 'PII', 'V').call(buffer, address, 1)
  EngineTest.assert_equal([0xC3, 0], buffer.unpack('C*'), 'bytes')
end

EngineTest.test('RtlMoveMemory writes one byte into a UTF-8 character') do
  address = DL.malloc(1)
  DL::CPtr.new(address, 1)[0] = 0x68
  buffer = [0xC3, 0xA9].pack('C*')
  buffer.force_encoding('UTF-8') if buffer.respond_to?(:force_encoding)
  Win32API.new('kernel32.dll', 'RtlMoveMemory', 'PII', 'V').call(buffer, address, 1)
  EngineTest.assert_equal([0x68, 0xA9], buffer.unpack('C*'), 'bytes')
end

# The script that many RPG Maker XP and VX games ship to keep a
# screenshot in each save (快速存储Bitmap的Marshal). Changed-special has it.
# A bitmap keeps its font in an instance variable, and Marshal writes those
# too.
class Font
  def marshal_dump; end

  def marshal_load(_data); end
end

class Bitmap
  RtlMoveMemory_pi = Win32API.new('kernel32', 'RtlMoveMemory', 'pii', 'i')
  RtlMoveMemory_ip = Win32API.new('kernel32', 'RtlMoveMemory', 'ipi', 'i')

  def _dump(_limit)
    data = 'rgba' * width * height
    RtlMoveMemory_pi.call(data, address, data.length)
    [width, height, Zlib::Deflate.deflate(data)].pack('LLa*')
  end

  def self._load(str)
    w, h, zdata = str.unpack('LLa*')
    b = new(w, h)
    RtlMoveMemory_ip.call(b.address, Zlib::Inflate.inflate(zdata), w * h * 4)
    b
  end

  def address
    buffer = 'rgba' * 1
    ad = (object_id * 2) + 16
    RtlMoveMemory_pi.call(buffer, ad, 4)
    ad = buffer.unpack('L')[0] + 8
    RtlMoveMemory_pi.call(buffer, ad, 4)
    ad = buffer.unpack('L')[0] + 16
    RtlMoveMemory_pi.call(buffer, ad, 4)
    buffer.unpack('L')[0]
  end
end

# 2 x 2 pixels, no two bytes the same.
def small_bitmap
  bitmap = Bitmap.new(2, 2)
  bitmap.raw_data = (1..16).to_a.pack('C*')
  bitmap
end

EngineTest.test('a bitmap in a save keeps its pixels') do
  bitmap = small_bitmap
  copy = Marshal.load(Marshal.dump(bitmap))
  EngineTest.assert_equal([2, 2], [copy.width, copy.height], 'size')
  EngineTest.assert_equal(bitmap.raw_data.unpack('C*'), copy.raw_data.unpack('C*'), 'pixels')
end

# So that a save from Windows shows its picture here, and the reverse.
EngineTest.test('the address of a bitmap gives BGRA pixels, bottom row first') do
  bitmap = small_bitmap
  data = "\0" * 16
  Bitmap::RtlMoveMemory_pi.call(data, bitmap.address, 16)
  EngineTest.assert_equal([11, 10, 9, 12, 15, 14, 13, 16, 3, 2, 1, 4, 7, 6, 5, 8], data.unpack('C*'), 'bytes')
end

EngineTest.test('RtlMoveMemory reads and writes a part of a bitmap') do
  bitmap = small_bitmap
  data = "\0" * 6
  Bitmap::RtlMoveMemory_pi.call(data, bitmap.address + 6, 6)
  EngineTest.assert_equal([13, 16, 3, 2, 1, 4], data.unpack('C*'), 'bytes across two rows')
  Bitmap::RtlMoveMemory_ip.call(bitmap.address + 12, [70, 60, 50, 80].pack('C*'), 4)
  EngineTest.assert_equal([1, 2, 3, 4, 50, 60, 70, 80] + (9..16).to_a, bitmap.raw_data.unpack('C*'), 'pixels')
end

EngineTest.test('RtlMoveMemory stops at the end of a bitmap') do
  bitmap = small_bitmap
  data = "\xff" * 8
  Bitmap::RtlMoveMemory_pi.call(data, bitmap.address + 12, 8)
  EngineTest.assert_equal([7, 6, 5, 8, 255, 255, 255, 255], data.unpack('C*'), 'bytes read')
  Bitmap::RtlMoveMemory_ip.call(bitmap.address + 12, "\0" * 40, 40)
  EngineTest.assert_equal([1, 2, 3, 4, 0, 0, 0, 0] + (9..16).to_a, bitmap.raw_data.unpack('C*'), 'pixels')
  past_the_end = Bitmap::RtlMoveMemory_pi.call(data, bitmap.address + 16, 4)
  EngineTest.assert_equal(0, past_the_end, 'result past the end')
end

EngineTest.test('the address of a disposed bitmap leaves the buffer as it is') do
  bitmap = small_bitmap
  address = bitmap.address
  bitmap.dispose
  data = 'keep' * 1
  EngineTest.assert_equal(0, Bitmap::RtlMoveMemory_pi.call(data, address, 4), 'result')
  EngineTest.assert_equal('keep', data, 'buffer')
end

EngineTest.test('100 live bitmaps each keep their own address') do
  bitmaps = (0...100).map { |i| Bitmap.new(i + 1, 1) }
  addresses = bitmaps.map(&:address)
  EngineTest.assert_equal(100, addresses.uniq.size, 'different addresses')
  EngineTest.assert_equal(addresses, bitmaps.map(&:address), 'addresses read again')
end

# 64 MB of pixels.
EngineTest.test('RtlMoveMemory reaches the last pixel of a 4096 x 4096 bitmap') do
  bitmap = Bitmap.new(4096, 4096)
  neighbour = small_bitmap
  before = neighbour.raw_data
  last = bitmap.address + (4096 * 4096 * 4) - 4
  neighbour.address
  Bitmap::RtlMoveMemory_ip.call(last, [30, 20, 10, 255].pack('C*'), 4)
  data = "\0" * 4
  Bitmap::RtlMoveMemory_pi.call(data, last, 4)
  EngineTest.assert_equal([30, 20, 10, 255], data.unpack('C*'), 'bytes read back')
  color = bitmap.get_pixel(4095, 0)
  EngineTest.assert_equal([10, 20, 30], [color.red, color.green, color.blue].map(&:to_i), 'pixel')
  EngineTest.assert_equal(before.unpack('C*'), neighbour.raw_data.unpack('C*'), 'other bitmap')
  bitmap.dispose
end

EngineTest.test('100 live bitmaps each keep their own pixels in a save') do
  bitmaps = (0...100).map do |i|
    bitmap = Bitmap.new(1, 1)
    bitmap.raw_data = [i, i, i, 255].pack('C*')
    bitmap
  end
  copies = bitmaps.map { |bitmap| Marshal.load(Marshal.dump(bitmap)) }
  EngineTest.assert_equal((0...100).to_a, copies.map { |copy| copy.raw_data.unpack('C')[0] }, 'red values')
end

EngineTest.finish
exit
