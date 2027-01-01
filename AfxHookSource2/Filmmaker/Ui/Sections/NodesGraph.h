#pragma once

// Config › Nodes: the graph editor drawn over the game picture (Section::Overlay). The port of the
// Panorama NODES tab's EFFECT NODE GRAPH window (ConfigHudNodesTabJs.h): node cards with their pins
// and settings rows, the wires between them, and the pointer rules of Blender and Nuke:
//   press a node and drag            select and move it ("move" is sent on release)
//   drag from an output pin          a wire; drop it on an input to connect, on empty space to add a
//                                    node that takes it; a click on the pin arms it for a click on an input
//   drag from a connected input      pick the wire up again
//   drag empty space                 pan; a click there clears the selection
//   wheel                            zoom about the pointer; Shift+wheel pans sideways, Ctrl+wheel up and down
//   right-click                      node: on/off, duplicate, disconnect, delete; wire: disconnect;
//                                    empty: the searchable add menu
//   a settings row on a card         a slider (drag), a switch (click) or a choice (click: next, drag: pick)
// The title bar holds + Add node, Arrange, Frame all and Close.
//
// The canvas fills the game picture (Studio's viewer; in Viewfinder the open middle of the screen,
// behind the floating cards). Whether it is open is UI state (kOpenFlag); pan and zoom are UI state
// too (c.Value). Node positions are the feature's: a move is queued once, on release.
//
// Engine-free.

#include "NodesData.h"

namespace Filmmaker {
namespace Ui {
namespace NodesGraph {

// c.Flag id: the canvas is open. Opens by default while Config › Nodes is selected.
constexpr const char* kOpenFlag = "config.nodes.graph";

bool IsOpen(PanelCtx& c);
// Opens or closes the canvas, and tells the feature (`mirv_filmmaker nodes canvas open|close`) so its
// own flag, which a graph reset clears, says the same.
void SetOpen(PanelCtx& c, bool open);

// Every frame while the section is selected, canvas open or not: follows the feature's canvas flag,
// lays a fresh overlapping graph out again (a preset, a reset), drops stale local overrides.
void Sync(PanelCtx& c);

// Delete removes, Ctrl+D duplicates, Ctrl+B toggles bypass on the selected node (not Final Output),
// Home / Ctrl+0 frames all, and Ctrl+Shift+A opens Quick-Add unless text is being typed.
void Keys(PanelCtx& c);

// Esc pops 1 transient graph layer (active drag w/ wire rollback -> pending click-to-connect pin).
bool Escape(PanelCtx& c);
// Clears transient gesture/pending state when leaving Config › Nodes.
void Leave();

// The canvas over game (Shell::GameRect()).
void Overlay(PanelCtx& c, const Rect& game);

// A node's selection as the canvas shows it this frame (a press selects before the feature answers).
int SelectedId(const NodesModel& m);

} // namespace NodesGraph
} // namespace Ui
} // namespace Filmmaker
