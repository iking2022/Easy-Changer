#pragma once

#include <filesystem>
#include <vector>

namespace SkinImages {

// Exports a compiled Source 2 .vtex_c image resource to a PNG file.
bool ExportPNG(const std::vector<char>& resource, const std::filesystem::path& output);

// Converts a JPG/PNG image into a Source 2 v12 .vtex_c preview resource (capped at 1024px).
bool WritePreviewVtex(const std::filesystem::path& imageFile, const std::filesystem::path& outputVtexC);

// Convert the bundled easychanger portraits and icons to mounted Panorama textures.
bool PrepareMenuAtlas(const std::filesystem::path& atlasFile, const std::filesystem::path& outputDir);

} // namespace SkinImages
