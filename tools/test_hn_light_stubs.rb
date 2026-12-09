#!/usr/bin/env ruby
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Tests the HN_Light stubs in scripts/postload/rgss_plugin_stubs.rb
# against the game's own HN_Light 1.0.1.2 Sprite_Dark ("undefined
# method `dispose' for nil" when the map scene ends). The postload
# runs after the game scripts, so the stub replaces only some of the
# game's methods. The others must still work.
# Run: ruby mkxp-z-apple-mobile/tools/test_hn_light_stubs.rb

require_relative 'assertion_count'

ROOT = File.expand_path('..', __dir__)

def assert_eq(actual, expected, label)
  asserted
  return if actual == expected

  warn "FAIL: #{label}\n  expected: #{expected.inspect}\n  actual:   #{actual.inspect}"
  exit 1
end

def assert_no_raise(label)
  asserted
  yield
rescue StandardError => e
  warn "FAIL: #{label}\n  raised: #{e.class}: #{e.message}"
  exit 1
end

class Color
  def initialize(*); end
end

class Rect; end

class Bitmap
  attr_reader :fills

  def initialize(*)
    @fills = 0
    @disposed = false
  end

  def dispose
    @disposed = true
  end

  def disposed?
    @disposed
  end

  def fill_rect(*)
    @fills += 1
  end

  def rect
    Rect.new
  end

  def draw_text(*); end
  def text_size(*); end
end

class Sprite
  attr_accessor :bitmap, :zoom_x, :zoom_y, :blend_type, :z, :visible

  def initialize(_viewport = nil)
    @disposed = false
  end

  def dispose
    @disposed = true
  end

  def disposed?
    @disposed
  end

  def update; end
end

module Graphics
  def self.width
    544
  end

  def self.height
    416
  end
end

# The Sprite_Dark of the game script HN_Light 1.0.1.2, as the game
# ships it. Only the bodies that the stub does not replace matter.
module HN_Light
  SIMPLIFY = 1
  LIGHTS = [['light5', 1, 1.5, 0, 0]].freeze
end

class Sprite_Dark < Sprite
  @@base_color = Color.new(255, 255, 255)

  def initialize(viewport = nil)
    super
    @zoom = 2
    self.bitmap = Bitmap.new(Graphics.width / @zoom, Graphics.height / @zoom)
    self.bitmap.fill_rect(self.bitmap.rect, @@base_color)
    self.blend_type = 2
    self.visible = false
    @light_cache = {}
  end

  def add_light(_charactor)
    raise 'the game add_light must not run: it needs the light images'
  end

  def refresh
    self.bitmap.fill_rect(self.bitmap.rect, @@base_color)
    add_light($game_player)
  end

  def update
    super
    refresh
  end

  def dispose
    self.bitmap.dispose
    @light_cache.values.each(&:dispose)
    super
  end
end

load File.join(ROOT, 'scripts/postload/rgss_plugin_stubs.rb')

# Spriteset_Map#create_dark, #update_dark (with the dark switch on)
# and #dispose_dark, in the order the map scene calls them.
dark = nil
assert_no_raise('the map scene makes the dark sprite') { dark = Sprite_Dark.new(nil) }
bitmap = dark.bitmap
dark.visible = true
assert_no_raise('the dark sprite updates with the dark switch on') { dark.update }
assert_no_raise('the map scene disposes the dark sprite') { dark.dispose }
assert_eq(dark.disposed?, true, 'the dark sprite is disposed')
assert_eq(bitmap && bitmap.disposed?, true, 'the bitmap of the dark sprite is disposed')
assert_eq(bitmap.fills, 0, 'the stub draws no darkness, so the map stays visible')

light = nil
assert_no_raise('a light needs no light image') { light = HN_Light::Light.new(1, 2) }
assert_no_raise('a light disposes') { light.dispose }

test_passed('test_hn_light_stubs', 8)
