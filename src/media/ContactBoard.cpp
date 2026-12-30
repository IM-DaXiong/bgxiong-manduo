#include "media/ContactBoard.h"

#include "common/PathUtf8.h"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <memory>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

#ifdef MANDUO_STILL_IMAGE
#include <QBuffer>
#include <QByteArray>
#include <QImage>
#include <QString>
#endif

namespace manduo::media {
namespace {

inline uint8_t clampU8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

// Minimal 5x7 ASCII bitmap glyphs (columns 0..4, bit 0 = top row, bit 6 = bottom row).
// Covers uppercase A-Z, digits 0-9, space, and common label punctuation (: . - _ # / + %).
struct Glyph {
    char ch;
    uint8_t rows[7]; // 5-bit mask per row (MSB bit4 = leftmost pixel)
};

static const Glyph kFont[] = {
    {' ', {0x00,0x00,0x00,0x00,0x00,0x00,0x00}},
    {'0', {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}},
    {'1', {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}},
    {'2', {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}},
    {'3', {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}},
    {'4', {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}},
    {'5', {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}},
    {'6', {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}},
    {'7', {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}},
    {'8', {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}},
    {'9', {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}},
    {'A', {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}},
    {'B', {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
    {'C', {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}},
    {'D', {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}},
    {'E', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}},
    {'F', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}},
    {'G', {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}},
    {'H', {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}},
    {'I', {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}},
    {'J', {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}},
    {'K', {0x11,0x12,0x14,0x18,0x14,0x12,0x11}},
    {'L', {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
    {'M', {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}},
    {'N', {0x11,0x19,0x15,0x13,0x11,0x11,0x11}},
    {'O', {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}},
    {'P', {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}},
    {'Q', {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}},
    {'R', {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
    {'S', {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}},
    {'T', {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
    {'U', {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}},
    {'V', {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}},
    {'W', {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}},
    {'X', {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}},
    {'Y', {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}},
    {'Z', {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}},
    {'#', {0x0A,0x0A,0x1F,0x0A,0x1F,0x0A,0x0A}},
    {':', {0x00,0x04,0x04,0x00,0x04,0x04,0x00}},
    {'.', {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}},
    {'-', {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}},
    {'_', {0x00,0x00,0x00,0x00,0x00,0x00,0x1F}},
    {'/', {0x01,0x02,0x02,0x04,0x08,0x08,0x10}},
    {'+', {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}},
    {'%', {0x19,0x19,0x02,0x04,0x08,0x13,0x13}},
    {'(', {0x02,0x04,0x08,0x08,0x08,0x04,0x02}},
    {')', {0x08,0x04,0x02,0x02,0x02,0x04,0x08}},
};

const Glyph* findGlyph(char c) {
    const char uc = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (const auto& g : kFont) {
        if (g.ch == uc) return &g;
    }
    return &kFont[0];
}

bool encodeJpegFfmpegBytes(int w, int h, const std::vector<uint8_t>& rgb, int quality, std::vector<uint8_t>& outBytes) {
    if (w <= 0 || h <= 0 || rgb.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 3) return false;
    const AVCodec* enc = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
    if (!enc) return false;
    auto freeCodec = [](AVCodecContext* c) { avcodec_free_context(&c); };
    std::unique_ptr<AVCodecContext, decltype(freeCodec)> ctx(avcodec_alloc_context3(enc), freeCodec);
    if (!ctx) return false;
    ctx->width = w;
    ctx->height = h;
    ctx->time_base = AVRational{1, 25};
    ctx->pix_fmt = AV_PIX_FMT_YUVJ420P;
    ctx->flags |= AV_CODEC_FLAG_QSCALE;
    const int qscale = std::clamp((100 - quality) / 6 + 2, 2, 18);
    ctx->global_quality = FF_QP2LAMBDA * qscale;
    if (avcodec_open2(ctx.get(), enc, nullptr) < 0) return false;

    auto freeFr = [](AVFrame* f) { av_frame_free(&f); };
    auto freePkt = [](AVPacket* p) { av_packet_free(&p); };
    std::unique_ptr<AVFrame, decltype(freeFr)> fr(av_frame_alloc(), freeFr);
    std::unique_ptr<AVPacket, decltype(freePkt)> pkt(av_packet_alloc(), freePkt);
    if (!fr || !pkt) return false;
    fr->format = ctx->pix_fmt;
    fr->width = w;
    fr->height = h;
    if (av_frame_get_buffer(fr.get(), 32) < 0) return false;

    for (int y = 0; y < h; ++y) {
        uint8_t* yRow = fr->data[0] + y * fr->linesize[0];
        for (int x = 0; x < w; ++x) {
            const size_t o = (static_cast<size_t>(y) * w + x) * 3;
            const int r = rgb[o], g = rgb[o + 1], b = rgb[o + 2];
            yRow[x] = clampU8((77 * r + 150 * g + 29 * b + 128) >> 8);
        }
    }
    const int cw = (w + 1) / 2;
    const int ch = (h + 1) / 2;
    for (int cy = 0; cy < ch; ++cy) {
        const int sy = std::min(h - 1, cy * 2);
        uint8_t* uRow = fr->data[1] + cy * fr->linesize[1];
        uint8_t* vRow = fr->data[2] + cy * fr->linesize[2];
        for (int cx = 0; cx < cw; ++cx) {
            const int sx = std::min(w - 1, cx * 2);
            const size_t o = (static_cast<size_t>(sy) * w + sx) * 3;
            const int r = rgb[o], g = rgb[o + 1], b = rgb[o + 2];
            uRow[cx] = clampU8(((-43 * r - 85 * g + 128 * b + 128) >> 8) + 128);
            vRow[cx] = clampU8(((128 * r - 107 * g - 21 * b + 128) >> 8) + 128);
        }
    }
    fr->pts = 0;
    if (avcodec_send_frame(ctx.get(), fr.get()) < 0) return false;
    if (avcodec_receive_packet(ctx.get(), pkt.get()) < 0) return false;
    outBytes.assign(pkt->data, pkt->data + pkt->size);
    return !outBytes.empty();
}

}  // namespace

std::string normalizeImageFormat(const std::string& fmt) {
    std::string s = fmt;
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (s.empty() || s == "jpg" || s == "jpeg") return "jpeg";
    if (s == "png") return "png";
    return {};
}

std::string imageExtension(const std::string& normalizedFormat) {
    return (normalizedFormat == "png") ? ".png" : ".jpg";
}

std::string imageMimeType(const std::string& normalizedFormat) {
    return (normalizedFormat == "png") ? "image/png" : "image/jpeg";
}

void drawBitmapLabel(std::vector<uint8_t>& rgb, int imgW, int imgH,
                     int x, int y, const std::string& text, int scale) {
    if (text.empty() || imgW <= 0 || imgH <= 0 || scale < 1) return;
    if (rgb.size() < static_cast<size_t>(imgW) * static_cast<size_t>(imgH) * 3) return;
    const int charW = 6 * scale;
    const int textW = static_cast<int>(text.size()) * charW;
    const int textH = 7 * scale;
    const int pad = std::max(2, scale * 2);
    const int bx0 = std::max(0, x);
    const int by0 = std::max(0, y);
    const int bx1 = std::min(imgW, bx0 + textW + pad * 2);
    const int by1 = std::min(imgH, by0 + textH + pad * 2);
    // Semi-transparent dark pill background for high contrast.
    for (int py = by0; py < by1; ++py) {
        for (int px = bx0; px < bx1; ++px) {
            const size_t o = (static_cast<size_t>(py) * imgW + px) * 3;
            rgb[o]     = static_cast<uint8_t>((rgb[o] * 55 + 16 * 200) / 255);
            rgb[o + 1] = static_cast<uint8_t>((rgb[o + 1] * 55 + 18 * 200) / 255);
            rgb[o + 2] = static_cast<uint8_t>((rgb[o + 2] * 55 + 22 * 200) / 255);
        }
    }
    int cx = bx0 + pad;
    const int cy = by0 + pad;
    for (char ch : text) {
        const Glyph* g = findGlyph(ch);
        for (int row = 0; row < 7; ++row) {
            const uint8_t mask = g->rows[row];
            for (int col = 0; col < 5; ++col) {
                if ((mask & (1 << (4 - col))) == 0) continue;
                for (int sy = 0; sy < scale; ++sy) {
                    const int py = cy + row * scale + sy;
                    if (py < 0 || py >= imgH) continue;
                    for (int sx = 0; sx < scale; ++sx) {
                        const int px = cx + col * scale + sx;
                        if (px < 0 || px >= imgW) continue;
                        const size_t o = (static_cast<size_t>(py) * imgW + px) * 3;
                        // Warm accent-tinted bright text (#ffe08a) readable over any frame.
                        rgb[o] = 255;
                        rgb[o + 1] = 224;
                        rgb[o + 2] = 138;
                    }
                }
            }
        }
        cx += charW;
    }
}

bool encodeRgbImageBytes(int w, int h, const std::vector<uint8_t>& rgb,
                         std::vector<uint8_t>& outBytes,
                         const std::string& format, int jpegQuality) {
    outBytes.clear();
    if (w <= 0 || h <= 0 || rgb.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 3) return false;
    const std::string norm = normalizeImageFormat(format);
    if (norm.empty()) return false;
#ifdef MANDUO_STILL_IMAGE
    QImage img(rgb.data(), w, h, w * 3, QImage::Format_RGB888);
    QByteArray ba;
    QBuffer buf(&ba);
    if (buf.open(QIODevice::WriteOnly)) {
        const char* qtFmt = (norm == "png") ? "PNG" : "JPEG";
        const int q = (norm == "png") ? -1 : std::clamp(jpegQuality, 20, 100);
        if (img.save(&buf, qtFmt, q) && !ba.isEmpty()) {
            outBytes.assign(reinterpret_cast<const uint8_t*>(ba.constData()),
                            reinterpret_cast<const uint8_t*>(ba.constData()) + ba.size());
            return true;
        }
    }
#endif
    if (norm == "jpeg") {
        return encodeJpegFfmpegBytes(w, h, rgb, jpegQuality, outBytes);
    }
    return false;
}

bool writeRgbImage(const std::filesystem::path& path, int w, int h,
                   const std::vector<uint8_t>& rgb,
                   const std::string& format, int jpegQuality) {
    std::vector<uint8_t> bytes;
    if (!encodeRgbImageBytes(w, h, rgb, bytes, format, jpegQuality)) return false;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    auto tmp = path;
    tmp += ".tmp";
    std::ofstream out(tmp, std::ios::binary);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out) return false;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        std::filesystem::rename(tmp, path, ec);
    }
    return !ec;
}

bool writeContactBoard(const std::filesystem::path& path,
                       const std::vector<BoardTile>& tiles,
                       int maxCols,
                       bool drawLabels,
                       const std::string& format,
                       int jpegQuality,
                       int* outSheetW,
                       int* outSheetH,
                       std::vector<uint8_t>* outSheetRgb) {
    if (tiles.empty()) return false;
    const int cols = std::max(1, std::min<int>(maxCols > 0 ? maxCols : 4, static_cast<int>(tiles.size())));
    const int rows = (static_cast<int>(tiles.size()) + cols - 1) / cols;
    int cellW = 0, cellH = 0;
    for (const auto& t : tiles) {
        cellW = std::max(cellW, t.width);
        cellH = std::max(cellH, t.height);
    }
    if (cellW <= 0 || cellH <= 0) return false;
    const int gap = 4;
    const int sheetW = cols * cellW + (cols - 1) * gap;
    const int sheetH = rows * cellH + (rows - 1) * gap;
    std::vector<uint8_t> canvas(static_cast<size_t>(sheetW) * static_cast<size_t>(sheetH) * 3, 20);
    for (size_t idx = 0; idx < tiles.size(); ++idx) {
        const auto& t = tiles[idx];
        if (t.width <= 0 || t.height <= 0 ||
            t.rgb.size() < static_cast<size_t>(t.width) * static_cast<size_t>(t.height) * 3) continue;
        const int col = static_cast<int>(idx) % cols;
        const int row = static_cast<int>(idx) / cols;
        const int ox = col * (cellW + gap);
        const int oy = row * (cellH + gap);
        for (int y = 0; y < t.height; ++y) {
            const auto srcRow = static_cast<size_t>(y) * t.width * 3;
            const auto dstRow = (static_cast<size_t>(oy + y) * sheetW + ox) * 3;
            std::copy_n(t.rgb.data() + srcRow, static_cast<size_t>(t.width) * 3, canvas.data() + dstRow);
        }
        if (drawLabels && !t.label.empty()) {
            const int scale = (cellW >= 420) ? 2 : 1;
            drawBitmapLabel(canvas, sheetW, sheetH, ox + 4, oy + 4, t.label, scale);
        }
    }
    if (outSheetW) *outSheetW = sheetW;
    if (outSheetH) *outSheetH = sheetH;
    const bool ok = writeRgbImage(path, sheetW, sheetH, canvas, format, jpegQuality);
    if (outSheetRgb) *outSheetRgb = std::move(canvas);
    return ok;
}

}  // namespace manduo::media
