// 离线验证 PracticeUi.looksGenerated：把"我们生成的包"与"导入的第三方包"分开。
//
// 为什么需要（C4）：可删列表的过滤条件如果太宽，用户会在删除界面里看到不该删的东西；
// 太窄则一个都列不出来（第一版就是这样，列表是空的）。这里用**真实包名**跑一遍。
//
// 放在 com.arcpractice 包里，才能调到包可见的 looksGenerated；
// 这个文件**不在** ui/java 源码树里，所以不会被 d8 打进 APK。
//
//   javac -encoding UTF-8 -d .build-verify tools/LooksGeneratedVerify.java   （配合 -cp .build-verify）
//   java -cp .build-verify com.arcpractice.LooksGeneratedVerify
package com.arcpractice;

public final class LooksGeneratedVerify {

    /** 必须判为"我们生成的"（命名契约见 PracticeGenerator）。 */
    static final String[] GENERATED = {
        "cyaegha_FTR_n_1-120_090",
        "cyaegha_FTR_n_1-1141_090",
        "cyaegha_FTR_t_0-139350_100",
        "anokumene_FTR_t_0-114677_100",
        "tempestissimo_BYD_t_66606-136329_050",
        "sheriruth_FTR_t_0-134918_060",
        "DIE IN_FTR_t_59999-149727_050",      // 源曲 id 含空格
        "#1f1e33_FTR_t_102060-157790_050",    // 源曲 id 含 '#'
        "finalstep_FTR_t_6137-110224_075",
        "clotho_FTR_t_20723-58965_063",
        "ifi_FTR_t_84971-157790_050",
    };

    /** 必须**不**判为我们生成的（官方 id、第三方包、边界情况）。 */
    static final String[] NOT_GENERATED = {
        "arcahv", "cyaegha", "tempestissimo", "sheriruth",
        "axiumcris", "dualdoom", "neokosmo", "yourbestn",
        "welcomequeen", "worldender", "dyinglight",
        "some_fanpack_song",                  // 第三方包常见形态
        "MySong_PRS_t_0-30000",               // 缺速度段 ⇒ 不完整
        "MySong_FTR_x_0-30000_075",           // 方式不是 t/n
        "MySong_XXX_t_0-30000_075",           // 难度不是已知字母
        "MySong_FTR_t_abc-def_075",           // 区间不是数字
        "MySong_FTR_t_0-30000_7",             // 速度不足两位
        "",                                   // 空
    };

    public static void main(String[] args) {
        int bad = 0;
        System.out.println("== 必须判为「我们生成的」 ==");
        for (String s : GENERATED) {
            final boolean got = PracticeUi.looksGenerated(s);
            if (!got) bad++;
            System.out.printf("  %-40s %s%n", s, got ? "OK" : "**漏判**");
        }
        System.out.println();
        System.out.println("== 必须**不**判为我们生成的 ==");
        for (String s : NOT_GENERATED) {
            final boolean got = PracticeUi.looksGenerated(s);
            if (got) bad++;
            System.out.printf("  %-40s %s%n", s, got ? "**误判**" : "OK");
        }
        System.out.println();
        System.out.println(bad == 0
                ? "结论：分类器全对（" + GENERATED.length + " 正例 + " + NOT_GENERATED.length
                  + " 反例，0 错）"
                : "结论：" + bad + " 处不符 —— 先修再上机");
        if (bad != 0) System.exit(1);
    }
}
