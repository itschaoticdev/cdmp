#pragma once
// [coop] no_menu_pause (0.5.70, on by default since 0.5.71): while co-op is connected the
// game does not freeze when we open a menu (inventory, map, skills). Menus
// slow the world through the UI time scale (the first open view's timeScale,
// game function at kUiTimeScale), which the frame's dt is multiplied by: our
// world stood still while the other player's ran on, so their copy and our
// enemies froze for them. With this on, that scale stays 1 while connected.
// Gameplay slow motion takes another path and is untouched.
// Idea: Seamless Co-op Together's research (ui_pause_logic.h, build 2976),
// ported to 4014 by its function head.

namespace cdmp::net {

bool menu_pause_install();             // once; false when the function is not recognised
void menu_pause_set_active(bool on);   // co-op connected
bool menu_pause_installed();

}  // namespace cdmp::net
