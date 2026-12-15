# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

$script_folder_order = ['001_first.rb']

def script_folder_message
  'rb'
end

# The window helper of Pokemon Essentials. Ruby 2 and later have a
# private method with this name on the main object and on Module.
def using(window)
  yield
ensure
  window.clear
end

def script_folder_prompt(window)
  using(window) { 'answer' }
end
