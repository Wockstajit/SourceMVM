#pragma once
#include "SceneKeyframeTrackMath.h"
namespace Filmmaker::SceneKeys {
const std::vector<ChannelSpec>& Catalog();
// O(1) lookup into Catalog() (or ObjectSpecById for "obj.*"), replacing O(N) FindSpec scans.
const ChannelSpec* FindCatalogSpec(const std::string& id);
}
