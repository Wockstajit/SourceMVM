#pragma once

// The real CS2 player model on the UI's animation cards and clip rows (Ui/UiModelStage.h): Bots, Ragdolls
// and the Scene editor's animation list.
//
// The model is the game's own MapPlayerPreviewPanel (the buy menu's character), which only Panorama can
// host. One panel stands behind the UI panel the cards are in, which hides it, and the renderer keeps
// pictures of that part of the frame before the UI is drawn (DrawSnapshot::Shot): one that follows the clip
// playing, for the card and the row under the mouse, and one still per clip for the other rows. The stills
// are taken one after another, a few frames each. That works the same in both layouts.
//
// The poses are written by the modules that own the clips: ActorAnim::SetPreview and DeathAnimPreview.

namespace Filmmaker {
namespace Ui {

struct DrawSnapshot;

void ModelStage_Install();

// Main thread, once a frame after the UI was built: puts the model behind the panel that asked for it and
// poses it, or puts it away when nothing did.
void ModelStage_MainThreadFrame();

// Adds the picture to take from this frame, if one is due.
void ModelStage_FillShot(DrawSnapshot& s);

// A model is up. Arms what a preview panel needs to draw while the demo is paused (Filmmaker.cpp).
bool ModelStage_Active();

} // namespace Ui
} // namespace Filmmaker
