#include "utils/PackTileImage.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <zlib.h>

#include "config/CustomChartConfig.h"
#include "utils/Log.h"

namespace arc_helper {
namespace {

// 调色：与 tools/make_pack_tile.py 保持一致（改一处就要改两处）。
struct Rgb {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
};

constexpr Rgb kTop{26, 20, 48};
constexpr Rgb kBottom{9, 8, 20};
constexpr Rgb kBand{126, 92, 214};
constexpr Rgb kAccent{232, 226, 255};
constexpr Rgb kGlow{168, 132, 255};

// 源曲包用的青色系（同样的构图、换色，两个包一眼能分开）。
constexpr Rgb kSourceTop{14, 32, 44};
constexpr Rgb kSourceBottom{6, 12, 20};
constexpr Rgb kSourceBand{72, 176, 206};
constexpr Rgb kSourceAccent{214, 244, 255};
constexpr Rgb kSourceGlow{96, 208, 226};

struct Theme {
    Rgb top;
    Rgb bottom;
    Rgb band;
    Rgb accent;
    Rgb glow;
};

Theme ThemeOf(PackTilePalette palette) {
    if (palette == PackTilePalette::kSource) {
        return Theme{kSourceTop, kSourceBottom, kSourceBand, kSourceAccent, kSourceGlow};
    }
    return Theme{kTop, kBottom, kBand, kAccent, kGlow};
}

Rgb Lerp(const Rgb &a, const Rgb &b, double t) {
    const auto mix = [t](uint8_t x, uint8_t y) {
        const double v = x + (static_cast<double>(y) - x) * t;
        return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0, 255.0)));
    };
    return Rgb{mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b)};
}

uint32_t Crc32(const uint8_t *data, size_t size) {
    return static_cast<uint32_t>(crc32(0L, data, static_cast<uInt>(size)));
}

void AppendBe32(std::string &out, uint32_t value) {
    out.push_back(static_cast<char>((value >> 24) & 0xFF));
    out.push_back(static_cast<char>((value >> 16) & 0xFF));
    out.push_back(static_cast<char>((value >> 8) & 0xFF));
    out.push_back(static_cast<char>(value & 0xFF));
}

void AppendChunk(std::string &out, const char *tag, const std::string &payload) {
    AppendBe32(out, static_cast<uint32_t>(payload.size()));
    const size_t crc_start = out.size();
    out.append(tag, 4);
    out.append(payload);
    const uint32_t crc = Crc32(reinterpret_cast<const uint8_t *>(out.data() + crc_start),
                               out.size() - crc_start);
    AppendBe32(out, crc);
}

// 像素算法（与 tools/make_pack_tile.py 的 build_pixels()+stars() 同构）。
std::vector<uint8_t> BuildPixels(PackTilePalette palette) {
    const Theme theme = ThemeOf(palette);
    constexpr int w = kPackTileWidth;
    constexpr int h = kPackTileHeight;
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4, 0);
    const double cx = (w - 1) / 2.0;
    const double cy = (h - 1) / 2.0;
    for (int y = 0; y < h; ++y) {
        const double t = std::pow(static_cast<double>(y) / (h - 1), 0.85);
        const Rgb base = Lerp(theme.top, theme.bottom, t);
        for (int x = 0; x < w; ++x) {
            Rgb color = base;
            // 对角光带
            const double d = (x + y) - 0.62 * (w + h);
            const double ad = std::fabs(d);
            if (ad < 26.0) {
                const double k = std::pow(1.0 - ad / 26.0, 2.0) * 0.55;
                color = Lerp(color, theme.band, k);
            }
            // 中心光晕
            const double dx = x - cx;
            const double dy = y - cy;
            const double dist = std::sqrt(dx * dx + dy * dy);
            if (dist < 210.0) {
                const double k = std::pow(1.0 - dist / 210.0, 2.0) * 0.28;
                color = Lerp(color, theme.glow, k);
            }
            // 边框内描边
            const int edge = std::min(std::min(x, y), std::min(w - 1 - x, h - 1 - y));
            if (edge < 3) color = Lerp(color, theme.accent, 0.20);
            // 中央菱形轮廓
            const double dm = std::fabs(dx) / 96.0 + std::fabs(dy) / 168.0;
            if (dm > 0.86 && dm < 1.0) color = Lerp(color, theme.accent, 0.85);

            const size_t i = (static_cast<size_t>(y) * w + x) * 4;
            px[i] = color.r;
            px[i + 1] = color.g;
            px[i + 2] = color.b;
            px[i + 3] = 255;
        }
    }
    // 星点
    constexpr std::array<std::array<int, 3>, 5> stars = {{
        {78, 168, 3}, {300, 214, 2}, {96, 566, 2}, {286, 604, 3}, {188, 92, 2},
    }};
    for (const auto &star : stars) {
        const int sx = star[0];
        const int sy = star[1];
        const int rad = star[2];
        for (int y = std::max(0, sy - rad); y < std::min(h, sy + rad + 1); ++y) {
            for (int x = std::max(0, sx - rad); x < std::min(w, sx + rad + 1); ++x) {
                if ((x - sx) * (x - sx) + (y - sy) * (y - sy) > rad * rad) continue;
                const size_t i = (static_cast<size_t>(y) * w + x) * 4;
                px[i] = static_cast<uint8_t>(std::min(255, px[i] + 150));
                px[i + 1] = static_cast<uint8_t>(std::min(255, px[i + 1] + 150));
                px[i + 2] = static_cast<uint8_t>(std::min(255, px[i + 2] + 120));
            }
        }
    }
    return px;
}

} // namespace

std::string BuildPackTilePng(PackTilePalette palette) {
    const std::vector<uint8_t> px = BuildPixels(palette);
    const size_t stride = static_cast<size_t>(kPackTileWidth) * 4;

    // 原始扫描线：每行前面加一个 filter 字节（0 = None）
    std::string raw;
    raw.reserve((stride + 1) * kPackTileHeight);
    for (int y = 0; y < kPackTileHeight; ++y) {
        raw.push_back('\0');
        raw.append(reinterpret_cast<const char *>(px.data() + y * stride), stride);
    }

    uLongf bound = compressBound(static_cast<uLong>(raw.size()));
    std::string deflated(bound, '\0');
    const int rc = compress2(reinterpret_cast<Bytef *>(deflated.data()), &bound,
                             reinterpret_cast<const Bytef *>(raw.data()),
                             static_cast<uLong>(raw.size()), 9);
    if (rc != Z_OK) {
        ARC_LOGE("练习包瓦片：zlib 压缩失败 rc=%d", rc);
        return {};
    }
    deflated.resize(bound);

    std::string png;
    png.append("\x89PNG\r\n\x1a\n", 8);
    std::string ihdr;
    AppendBe32(ihdr, static_cast<uint32_t>(kPackTileWidth));
    AppendBe32(ihdr, static_cast<uint32_t>(kPackTileHeight));
    ihdr.push_back(8);    // bit depth
    ihdr.push_back(6);    // color type: RGBA
    ihdr.push_back(0);    // compression
    ihdr.push_back(0);    // filter
    ihdr.push_back(0);    // interlace
    AppendChunk(png, "IHDR", ihdr);
    AppendChunk(png, "IDAT", deflated);
    AppendChunk(png, "IEND", {});
    return png;
}

bool EnsurePackTileFile(const std::string &root_dir, std::string_view pack_id,
                        PackTilePalette palette) {
    if (root_dir.empty() || pack_id.empty()) return false;
    const std::filesystem::path path =
        std::filesystem::path(root_dir) / ("pack-tile-" + std::string(pack_id) + ".png");
    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec)) {
        const auto size = std::filesystem::file_size(path, ec);
        // 合理区间：太大或太小都说明文件坏了 ⇒ 重新生成
        if (!ec && size > 1024 && size < 4u * 1024 * 1024) return true;
    }
    const std::string png = BuildPackTilePng(palette);
    if (png.empty()) return false;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        ARC_LOGW("曲包瓦片：写不进去 %s", path.string().c_str());
        return false;
    }
    out.write(png.data(), static_cast<std::streamsize>(png.size()));
    out.close();
    if (!out) {
        ARC_LOGW("曲包瓦片：写入失败 %s", path.string().c_str());
        return false;
    }
    ARC_LOGI("曲包瓦片已生成：%s（%dx%d，%zu 字节）", path.string().c_str(),
             kPackTileWidth, kPackTileHeight, png.size());
    return true;
}

bool IsManagedPackTilePath(std::string_view game_path, std::string_view pack_id) {
    // 实测引擎会依次尝试这些形态（模块日志 `B2 定位`）：
    //   songs/pack/1080/select_generated.png
    //   Resources/songs/pack/1080/select_generated.png
    //   songs/pack/1080_select_generated.png
    //   songs/pack/select_generated.png
    // 统一按"文件名是不是 select_<包id>.png"判断，前缀一律不管。
    if (pack_id.empty()) return false;
    const size_t slash = game_path.rfind('/');
    const std::string_view file =
        slash == std::string_view::npos ? game_path : game_path.substr(slash + 1);
    std::string wanted = "select_";
    wanted += pack_id;
    wanted += ".png";
    return file == wanted;
}

} // namespace arc_helper
