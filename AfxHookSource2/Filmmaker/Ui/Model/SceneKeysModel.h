#pragma once

// Scene keys: what the Scene keys section and the timeline's scene rows read. Filled by
// Host/ModelSceneKeys.cpp in the game and by UiMockupNative/standins/SceneKeysStandin.cpp in the mockup.
//
// The section is a selector, not a value editor: turning a property on gives it a row in the
// timeline; values, keys and curves are edited there (UiTimelineScene.cpp).
//
// Engine-free.

#include <cstdint>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct SceneKeysModel {
	// A Bezier handle, relative to its key: tx is the fraction of the segment toward the neighbour, dv
	// the value offset from the key's value.
	struct Handle {
		bool active = false;           // false: this side is linear
		bool autoTan = false;          // Smooth: follows the neighbours
		double tx = 1.0 / 3.0;
		double dv = 0.0;
	};
	struct Key {
		int id = 0;                    // the track's key id (scenekeys graph select <channel> <id>)
		int tick = 0;
		double value = 0.0;            // the first component (a colour's red)
		bool sel = false;
		bool hold = false;             // the segment leaving it is a step
		Handle in, out;                // toward the previous / next key
	};
	struct Option {
		std::string value;             // what `scenekeys set` takes: "3", "sky_day01"
		std::string label;             // English, as the catalog names it
	};
	enum class Kind : uint8_t { Number, Angle, Colour, Toggle, Choice };

	// One animatable property: the catalog's (Movie/SceneKeyframeCatalog.cpp), then a scene object's.
	struct Property {
		std::string id;                // "env.fogDensity", "obj.7.x"
		std::string label;             // English, as the catalog names it
		bool common = true;            // listed by default; the rest sit under "More settings"
		bool on = false;               // armed: it has a strip
		bool muted = false;            // its keys are kept but drive nothing
		std::vector<Key> keys;         // ascending by tick

		Kind kind = Kind::Number;
		int channel = -1;              // its number in `scenekeys graph ...`
		int components = 1;            // Colour: 3 or 4, 0..255
		double min = 0.0, max = 1.0;
		// At the playhead: the key's own value there, else the resolved one.
		double value[4] = { 0.0, 0.0, 0.0, 0.0 };
		std::string choice;            // Choice: the option's value
		std::vector<Option> options;   // Choice only
		int object = -1;               // the scene object it belongs to, -1 the catalog's
		int part = 0;                  // of an object: neighbours with one number share a row (X Y Z)

		bool Stepped() const { return kind == Kind::Toggle || kind == Kind::Choice; }
		const Key* KeyAt(int tick) const {
			for (const Key& k : keys)
				if (k.tick == tick) return &k;
			return nullptr;
		}
	};
	std::vector<Property> props;

	// A card of properties (CONFIG's cards), in the order the section lists them.
	struct Group {
		std::string id;                // "environment.sky"
		std::string title;             // "Sky"
		int family = 0;                // 0 Camera, 1 Look, 2 Effects
		std::vector<int> props;        // indices into props, common ones first as the catalog orders them
	};
	std::vector<Group> groups;

	// The placed cameras and lights (and any other object with keys): each has rows on the timeline.
	struct Object {
		int id = 0;
		std::string name;              // "Spot light 7"
		bool camera = false;
		int first = 0, count = 0;      // its properties, in props
	};
	std::vector<Object> objects;

	int selCount = 0;                  // selected keys
	bool canPaste = false;             // keys were copied
	bool canUndo = false;
	bool canRedo = false;
	// The newest edit on the timeline is a scene key's, so Ctrl+Z / Ctrl+Y belong to the scene keys and
	// not to the camera path (Movie/EditOrderMath.h). Shared: one action edited both.
	bool undoNext = false, undoShared = false;
	bool redoNext = false, redoShared = false;
	enum class Save : unsigned char { Saved = 0, Saving = 1, Failed = 2 } save = Save::Saved;
	std::string error;                 // the last edit's error, "" none
};

} // namespace Ui
} // namespace Filmmaker
