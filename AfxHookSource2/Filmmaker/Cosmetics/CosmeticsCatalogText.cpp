#include "CosmeticsCatalogText.h"

namespace Filmmaker {

namespace {

// The .inc is a run of adjacent raw string literals, so it concatenates into one array here.
const char kCosmeticsCatalog[] =
#include "CosmeticsCatalog.inc"
	;

} // namespace

const char* CosmeticsCatalog_Text() { return kCosmeticsCatalog; }

} // namespace Filmmaker
