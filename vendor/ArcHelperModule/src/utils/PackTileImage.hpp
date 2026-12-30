#pragma once

#include <cstdint>
#include <string>

namespace arc_helper {

// B2：练习曲包的瓦片贴图。
//
// 为什么要自己画（实测证据，见 计划B-需要反汇编.md B2）：
//   引擎给包瓦片算的贴图路径是 `songs/pack/1080_select_<包id>.png`（还有 1080_ / 无前缀
//   等多个变体），实测它**确实来要** `…select_generated.png`（模块日志 `B2 定位`），
//   而官方 APK 里当然没有这个文件 ⇒ 瓦片画出来是空的，用户看到的就是"没有这个包"。
//   也就是说：包定义、曲子归属都早已正确，**唯一缺的是这张图**。
//
// 规格：374×750（官方 `songs/pack/*` 的主流尺寸，41 个包都用它）。
// 设计：深色渐变 + 对角光带 + 中央菱形与星点 —— 不用文字，包名由引擎按
// `name_localized` 画在图上方，图里再写一遍会重叠。
//
// 同一套像素算法在 PC 侧有 Python 版（`tools/make_pack_tile.py`），
// 用来出预览图肉眼确认"不像坏图"，两边保持同构。
inline constexpr int kPackTileWidth = 374;
inline constexpr int kPackTileHeight = 750;

// 曲包瓦片的配色：练习谱（紫）与源曲（青）要能一眼分开。
enum class PackTilePalette {
    kPractice,   // 紫罗兰
    kSource,     // 青蓝
};

// 生成 PNG 字节（8bit RGBA）。失败返回空。
std::string BuildPackTilePng(PackTilePalette palette);

// 确保 `<root>/pack-tile-<pack_id>.png` 存在（内容与 BuildPackTilePng 一致）。
// 已存在且尺寸合理时不重写。返回"文件可用"。
bool EnsurePackTileFile(const std::string &root_dir, std::string_view pack_id,
                        PackTilePalette palette);

// 判断某个游戏内资产路径是不是我们这两个包之一的瓦片
// （含引擎用到的各路径变体；`pack_id` 匹配上则返回 true）。
bool IsManagedPackTilePath(std::string_view game_path, std::string_view pack_id);

} // namespace arc_helper
