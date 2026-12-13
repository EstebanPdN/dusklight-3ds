#pragma once
#include "companion_model.hpp"
#include <string>

// Helpers of the Mac preview (companion_preview.cpp) for the page scene files.
dusk::native::lower::Image bti(const char* name);   // <assets-dir>/<name>.bti, empty when missing
void save(const std::string& path);                 // writes the lower canvas as a 320x240 .ppm
void setIcon(int key, dusk::native::lower::Image);  // item number or ICON_EXTRA_BASE+n
void previewMapScenes(dusk::companion::Snapshot base, const std::string& out);
void previewCollectScenes(dusk::companion::Snapshot base, const std::string& out);
