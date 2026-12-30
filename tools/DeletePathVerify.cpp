// 离线验证"删除时算出来的路径对不对"。
//
// 为什么必须验（C4 + C1 精神）：这两个纯函数决定了**删哪个目录**，
// 算错就会删错东西。它们不碰游戏状态，所以可以在这里直接跑真实路径样本。
//
//   g++/clang++ 均可（只用标准库）：
//   clang++ -std=c++23 -I vendor/ArcHelperModule/src -o .build-verify/DeletePathVerify tools/DeletePathVerify.cpp
//   .build-verify/DeletePathVerify
//
// include 的**就是模块里那个头**，不是复制品 —— 改了两边一起变。

#include "manager/custom_chart/CustomChartPaths.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using arc_helper::custom_chart_paths::DirectoryIsEmpty;
using arc_helper::custom_chart_paths::SongCacheDirOf;

namespace {

int g_failed = 0;

void Expect(const std::string &what, const std::string &got, const std::string &want) {
    const bool ok = got == want;
    if (!ok) g_failed++;
    std::printf("  %-58s %s\n", what.c_str(), ok ? "OK" : "**FAIL**");
    if (!ok) {
        std::printf("       got  = [%s]\n       want = [%s]\n", got.c_str(), want.c_str());
    }
}

} // namespace

int main() {
    // 真机上实测过的路径形态（cache 目录布局由导入器决定）
    const std::string cache = "/storage/emulated/0/Android/data/moe.inf.arc/files/"
                              "ArcHelper/cache";
    const std::string hash = "01d4f5f1c466ae7cc5a784d0831101ea67e83fcee23b68e5e276d4d3a94efcb4";
    const std::string id = "ah_axiumcris_01d4f5f1";

    std::printf("== SongCacheDirOf ==\n");
    Expect("正常形态（base.ogg）",
           SongCacheDirOf(cache + "/" + hash + "/" + id + "/base.ogg", id),
           cache + "/" + hash + "/" + id);
    Expect("嵌套资源（1080/base_256.jpg）",
           SongCacheDirOf(cache + "/" + hash + "/" + id + "/1080/base_256.jpg", id),
           cache + "/" + hash + "/" + id);
    Expect("谱面（0.aff）",
           SongCacheDirOf(cache + "/" + hash + "/" + id + "/0.aff", id),
           cache + "/" + hash + "/" + id);
    // id 在路径里出现两次 ⇒ 必须取**最后**一次（右边那个才是目录）
    Expect("id 重复出现时取最后一次",
           SongCacheDirOf("/tmp/" + id + "/x/" + hash + "/" + id + "/base.ogg", id),
           "/tmp/" + id + "/x/" + hash + "/" + id);
    // 没有结尾 '/' 的裸目录路径（防御）
    Expect("路径就是目录本身（无结尾斜杠）",
           SongCacheDirOf(cache + "/" + hash + "/" + id, id),
           cache + "/" + hash + "/" + id);
    // 找不到 ⇒ 空串（调用方必须当失败处理）
    Expect("id 不在路径里 ⇒ 空串", SongCacheDirOf(cache + "/" + hash + "/other/base.ogg", id), "");
    Expect("空 id ⇒ 空串", SongCacheDirOf(cache + "/" + hash + "/" + id + "/base.ogg", ""), "");
    Expect("空路径 ⇒ 空串", SongCacheDirOf("", id), "");
    // 前缀相似但不是同一个 id（子串陷阱）
    Expect("近似 id 不算命中",
           SongCacheDirOf(cache + "/" + hash + "/" + id + "X/base.ogg", id), "");

    std::printf("\n== DirectoryIsEmpty ==\n");
    const std::filesystem::path tmp =
        std::filesystem::temp_directory_path() / "arc_delete_path_verify";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp / "empty", ec);
    std::filesystem::create_directories(tmp / "full", ec);
    {
        std::ofstream(tmp / "full" / "a.bin") << "x";
    }
    Expect("不存在的目录算空", DirectoryIsEmpty((tmp / "missing").string()) ? "empty" : "not",
           "empty");
    Expect("空目录", DirectoryIsEmpty((tmp / "empty").string()) ? "empty" : "not", "empty");
    Expect("非空目录", DirectoryIsEmpty((tmp / "full").string()) ? "empty" : "not", "not");
    std::filesystem::remove_all(tmp, ec);

    std::printf("\n%s\n", g_failed == 0 ? "结论：全部通过" : "结论：有 FAIL —— 先修再上机");
    return g_failed == 0 ? 0 : 1;
}
