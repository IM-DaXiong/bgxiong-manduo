#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace manduo::media {

struct BoardTile {
    int width{0};
    int height{0};
    std::vector<uint8_t> rgb;
    std::string label;
};

// Draws ASCII text into an RGB24 buffer using a zero-dependency embedded 5x7 bitmap font.
// Works reliably inside headless CLI/MCP processes without QGuiApplication or Fontconfig.
void drawBitmapLabel(std::vector<uint8_t>& rgb, int imgW, int imgH,
                     int x, int y, const std::string& text, int scale = 2);

// Atomically writes an RGB24 image as JPEG (default, quality 80) or PNG.
// Uses Qt6::Gui QImage when MANDUO_STILL_IMAGE is defined, with FFmpeg MJPEG fallback for JPEG.
bool writeRgbImage(const std::filesystem::path& path, int w, int h,
                   const std::vector<uint8_t>& rgb,
                   const std::string& format = "jpeg", int jpegQuality = 80);

// Encodes an RGB24 image into memory bytes (JPEG or PNG) for MCP inline ImageContent.
bool encodeRgbImageBytes(int w, int h, const std::vector<uint8_t>& rgb,
                         std::vector<uint8_t>& outBytes,
                         const std::string& format = "jpeg", int jpegQuality = 80);

// Composites tiles into a grid contact sheet (optional bitmap labels) and writes JPEG/PNG.
bool writeContactBoard(const std::filesystem::path& path,
                       const std::vector<BoardTile>& tiles,
                       int maxCols = 4,
                       bool drawLabels = true,
                       const std::string& format = "jpeg",
                       int jpegQuality = 80,
                       int* outSheetW = nullptr,
                       int* outSheetH = nullptr,
                       std::vector<uint8_t>* outSheetRgb = nullptr);

// Normalizes requested image format string ("jpg"/"jpeg" -> "jpeg", "png" -> "png").
// Returns empty string for unsupported formats (including deprecated "ppm").
std::string normalizeImageFormat(const std::string& fmt);

std::string imageExtension(const std::string& normalizedFormat);
std::string imageMimeType(const std::string& normalizedFormat);

}  // namespace manduo::media
