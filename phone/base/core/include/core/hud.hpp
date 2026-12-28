#pragma once

/*
 * The Acquire hook fires for every GFx movie: the HUD, off-screen passes, the map, the pause menu.
 * The menu attaches only to the story-mode HUD.
 */

namespace ol {

void resetHud();

/* Returns the GFx context to draw into when this holder is the settled story-mode HUD, or nullptr.
 * Calls `dropped` when the movie that was used before is gone, with everything attached to it. */
void *selectHud(const void *holder, void (*dropped)());

/* The phone screen is a movie of its own. The same rules apply. */
void resetPhone();
void *selectPhone(const void *holder, void (*dropped)());

} // namespace ol
