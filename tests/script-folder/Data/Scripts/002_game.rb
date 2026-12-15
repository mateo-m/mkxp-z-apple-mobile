# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

$script_folder_order << '002_game.rb'

module Game
end

# GS Vitro keeps the last map in an instance variable of a top-level
# proc that the map scene calls.
$script_folder_on_map = proc do |map_id|
  @script_folder_map = map_id if @script_folder_map != map_id
end
