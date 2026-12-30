// The product name lives here and in the PRODUCT_* lines of CMakeLists.txt,
// which passes it in. Nothing else in the source spells it out.
#pragma once
#ifndef PRODUCT_NAME
#error "PRODUCT_NAME comes from CMakeLists.txt"
#endif
// Said wherever lens names are shown. The installers have the same words.
#define LENS_NOTE "Lens names only say what a look is matched to. Not affiliated with or endorsed by the lens makers."
