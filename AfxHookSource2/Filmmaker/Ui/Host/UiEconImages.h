#pragma once

// The pickers' thumbnails in the game: the UI asks Ui::RequestImage for "<img>" (a finish, a knife,
// gloves) or "agent:<img>" (an agent's square headshot), where <img> is the catalog's path under
// panorama/images/, or "sky:<material>" (a skybox, its panorama's horizon band). The first ask queues the picture and returns nothing (the tile shows its rarity
// panel); a worker thread reads it out of the install's csgo pak01 (MapData::ReadEconImage), shrinks
// it, and hands it to the renderer under its own image id. Later asks return that id. The newest few
// hundred stay; the least recently drawn are dropped past that.

namespace Filmmaker {
namespace Ui {

// Registers the image source with UiDraw (once; on the main thread before the first frame draws).
void EconImages_Install();

} // namespace Ui
} // namespace Filmmaker
