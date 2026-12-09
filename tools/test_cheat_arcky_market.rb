#!/usr/bin/env ruby
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Unit tests for the Get Items cheat in cheat_pe19.rb, in a game with the
# Arcky's Poke Market plugin (v1.6.0, "Plugins/Arcky's Poke Market/
# 001_PokeMarket_Main.rb"). That plugin replaces the mart adapter, the
# buy screen, and the item window. The stubs below copy the calls that
# those parts make.
# Run: ruby tools/test_cheat_arcky_market.rb

require_relative 'assertion_count'

SCRIPT = File.expand_path('../scripts/postload/cheat_pe19.rb', __dir__)

def assert_eq(actual, expected, label)
  asserted
  return if actual == expected

  warn "FAIL: #{label}\n  expected: #{expected.inspect}\n  actual:   #{actual.inspect}"
  exit 1
end

module MKXP
  def self.puts(_text); end
end

module GameData; end

PokemonMartAdapter = Class.new
PokemonMartScreen = Class.new
PokemonMart_Scene = Class.new

class Scene_Map
  def updateMaps; end
end

class Game_Player
  def passable?(_x, _y, _d, _strict = false)
    true
  end
end

load SCRIPT

# Essentials loads the game plugins after the engine postloads.
module APMSettings; end

class PokemonMartAdapter
  def getMoney
    case $currency.downcase
    when 'money' then $player[:money]
    when 'coins' then $player[:coins]
    end
  end

  def setMoney(value)
    case $currency.downcase
    when 'money' then $player[:money] = value
    when 'coins' then $player[:coins] = value
    end
  end

  def getPrice(_item, _selling = false, _discount = nil, qty = 1)
    500 * qty
  end

  def getDisplayPrice(item, selling = false, discount = nil, qty = 1)
    price = getPrice(item, selling, discount, qty)
    case $currency.downcase
    when 'money' then "$ #{price}"
    when 'coins' then "#{price} Coins"
    end
  end

  def getDisplayName(item)
    item.to_s
  end

  def addItem(item)
    $bag << item
  end
end

class BuyAdapter
  def initialize(adapter)
    @adapter = adapter
  end

  def getDisplayPrice(item, discount)
    @adapter.getDisplayPrice(item, false, discount)
  end
end

class PokemonMart_Scene
  attr_reader :shown

  def pbStartBuyScene(stock, _choice_stock, _stock_by_cat, adapter, discount)
    win_adapter = BuyAdapter.new(adapter)
    @shown = stock.map do |item|
      price = win_adapter.getDisplayPrice(item, discount)
      entry = $pokeMartTracker[:items].find { |e| e[:name] == item } if $pokeMartTracker.key?(:items)
      !entry.nil? && entry[:limit].zero? ? 'Out of Stock' : price
    end
    @choices = stock.dup
  end

  def pbChooseBuyItem
    raise 'Failed to delete stored items' if @choices.first == :BROKEN

    @choices.shift
  end

  def pbChooseNumber(_text, item, _maximum)
    item == :POTION ? 3 : 1
  end

  def pbEndBuyScene; end
end

class PokemonMartScreen
  def pbBuyScreen
    @scene.pbStartBuyScene(@stock, @choiceStock, @stockByCat, @adapter, @discount)
    loop do
      item = @scene.pbChooseBuyItem
      break unless item

      price = @adapter.getPrice(item, @discount)
      next if @adapter.getMoney < price

      if item == :BICYCLE
        @getSpeech[:BuyItemImportant]
        quantity = 1
      else
        entry = $pokeMartTracker[:items].find { |e| e[:name] == item } if $pokeMartTracker.key?(:items)
        @getSpeech[:BuyItemAmount]
        quantity = @scene.pbChooseNumber('', item, 999)
        next if !entry.nil? && entry[:limit].zero?

        entry[:limit] -= quantity unless entry.nil?
      end
      quantity.times { @adapter.addItem(item) }
      @adapter.setMoney(@adapter.getMoney - (price * quantity))
    end
    @scene.pbEndBuyScene
  end
end

def run_cheat(stock = %i[POTION BICYCLE])
  $bag = []
  scene = SceneCheat_Items.new
  ScreenCheat_Items.new(scene, stock).pbBuyScreen
  scene
end

$player = { :money => 100, :coins => 7 }

# The player opens the cheat menu before any Poke Market in this session.
$currency = nil
$pokeMartTracker = nil
scene = run_cheat
assert_eq(scene.shown, ['$ 0', '$ 0'], 'the cheat shows each item for free')
assert_eq($bag, %i[POTION POTION POTION BICYCLE], 'the cheat gives the items that the player picks')
assert_eq($player, { :money => 100, :coins => 7 }, 'the cheat takes no money')
assert_eq($currency, nil, 'the cheat puts back the currency of the last mart')
assert_eq($pokeMartTracker, nil, 'the cheat puts back the stock of the last mart')

# The last Poke Market sold Potions for coins, and it has none left.
$currency = 'Coins'
tracker = { :refresh => 'tomorrow', :items => [{ :name => :POTION, :limit => 0 }] }
$pokeMartTracker = tracker
scene = run_cheat
assert_eq(scene.shown, ['$ 0', '$ 0'], 'the cheat ignores the stock limits of the last mart')
assert_eq($bag, %i[POTION POTION POTION BICYCLE], 'the cheat gives an item that the last mart sold out')
assert_eq($currency, 'Coins', 'the cheat puts back the currency of the last mart')
assert_eq($pokeMartTracker.equal?(tracker), true, 'the cheat puts back the stock of the last mart')
assert_eq(tracker[:items], [{ :name => :POTION, :limit => 0 }], 'the cheat leaves the stock of the last mart')

# The game raises an error in the buy screen.
error = begin
  run_cheat(%i[BROKEN])
rescue RuntimeError => e
  e.message
end
assert_eq(error, 'Failed to delete stored items', 'the error of the buy screen reaches the game')
assert_eq($currency, 'Coins', 'the cheat puts back the currency after an error')
assert_eq($pokeMartTracker.equal?(tracker), true, 'the cheat puts back the stock after an error')

test_passed('test_cheat_arcky_market', 13)
