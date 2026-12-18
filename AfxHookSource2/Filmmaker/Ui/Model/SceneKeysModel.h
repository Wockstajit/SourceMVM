#pragma once

// Camera › Scene keys: what the scene keys section reads. Filled by Host/ModelSceneKeys.cpp in the
// game and by UiMockupNative/standins/SceneKeysStandin.cpp in the mockup.
//
// The section is a selector, not a value editor: turning a property on gives it a strip in the
// timeline; values, keys and curves are edited there.
//
// Engine-free.

#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct SceneKeysModel {
	// One animatable property of the catalog (Movie/SceneKeyframeCatalog.cpp).
	struct Property {
		std::string id;                // "env.fogDensity"
		std::string label;             // English, as the catalog names it
		bool common = true;            // listed by default; the rest sit under "More settings"
		bool on = false;               // armed: it has a strip
		std::vector<int> keys;         // the ticks of its keys, ascending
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

	bool canUndo = false;
	bool canRedo = false;
	enum class Save : unsigned char { Saved = 0, Saving = 1, Failed = 2 } save = Save::Saved;
	std::string error;                 // the last edit's error, "" none
};

} // namespace Ui
} // namespace Filmmaker
