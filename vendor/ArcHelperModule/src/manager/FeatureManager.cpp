#include "manager/FeatureManager.hpp"

#include "features/Autoplay.hpp"
#include "features/B3Dialog.hpp"
#include "features/CustomAbility.hpp"
#include "features/CustomCharts.hpp"
#include "features/CustomPartners.hpp"
#include "features/CxaThrowTracer.hpp"
#include "features/Logging.hpp"
#include "features/NetworkBlock.hpp"
#include "features/NetworkLogger.hpp"
#include "features/PartnerGate.hpp"
#include "features/RuntimeSpeed.hpp"
#include "features/SettingsPage.hpp"
#include "features/SslPinningBypass.hpp"
#include "manager/NetworkManager.hpp"
#include "utils/Log.h"

namespace arc_helper {

FeatureManager &FeatureManager::Instance() {
    static FeatureManager manager;
    return manager;
}

void FeatureManager::CreateAll() {
    std::scoped_lock lock(mutex_);
    CreateAllLocked();
}

void FeatureManager::CreateAllLocked() {
    if (created_) return;
    Logging::Instance();
    Autoplay::Instance();
    B3Dialog::Instance();
    CustomAbility::Instance();
    CxaThrowTracer::Instance();
    NetworkLogger::Instance();
    NetworkBlock::Instance();
    CustomCharts::Instance();
    CustomPartners::Instance();
    PartnerGate::Instance();
    RuntimeSpeed::Instance();
    SettingsPage::Instance();
    SslPinningBypass::Instance();
    created_ = true;
}

void FeatureManager::InstallAll(const cfg::GameProfile &profile) {
    std::scoped_lock lock(mutex_);
    CreateAllLocked();

    CxaThrowTracer::Instance().Install(profile);
    Autoplay::Instance().Install(profile);
    // B3：运行时倍率（时间轴侧）。与 CustomCharts 无关，独立安装；
    // profile 没给 timer 偏移的版本会自动跳过。
    RuntimeSpeed::Instance().Install(profile);
    // B3-UI：原生 UI 节点（默认关，配置 B3Dialog.enabled=true 开启）
    B3Dialog::Instance().Install(profile);
    // B3-UI：把练习面板搬进"设定"里的新页签（默认关，配置 SettingsPage.enabled=true 开启）
    SettingsPage::Instance().Install(profile);
    NetworkLogger::Instance().Install(profile);
    const bool custom_charts_active = CustomCharts::Instance().Enabled() &&
                                      profile.capabilities.custom_charts;
    NetworkBlock::Instance().Install(profile, custom_charts_active);
    if (NetworkManager::Instance().HooksInstalled()) {
        CustomCharts::Instance().Install(profile);
    } else if (custom_charts_active) {
        ARC_LOGE("CustomCharts: network isolation unavailable; loader kept disabled");
    }
    // 计划I：新增角色（名册合并 + 图片素材，都在 OpenHook 里换字节，无钩子）
    // 与"选中谁就开自动播放"的角色门（挂在既有网络处理器链上）。
    CustomPartners::Instance().Install(profile);
    PartnerGate::Instance().Install(profile);
    // 计划I：自制技能（风暴流血 + 下限逐渐变高）。装在角色门之后 —— 它靠"选中了谁"那一格
    // 决定这一局的血条归不归自己管；没取证血条偏移的版本自己短路（capabilities.custom_ability）。
    CustomAbility::Instance().Install(profile);
    SslPinningBypass::Instance().Install(profile);
}

} // namespace arc_helper
