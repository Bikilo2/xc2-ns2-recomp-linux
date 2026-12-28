// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "ui/xc2_hub_german.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

namespace xc2::ui {
// Follow the title's language for archive content until the player makes a choice.
// A Hub override is session-local and never alters guest language or save metadata.
enum class HubLanguage { Follow, Chinese, English, German };
inline std::atomic<HubLanguage> hub_language{HubLanguage::Follow};
// Set for a title language that is not Chinese: the Hub's own labels, which exist in Chinese and English only, are then
// English while Follow still picks the archive content in the title's language.
inline std::atomic<bool> hub_follow_english{false};
// Set for a German title language: Follow then shows the Hub in German.
inline std::atomic<bool> hub_follow_german{false};
inline bool hub_german() {
    const auto choice = hub_language.load();
    return choice == HubLanguage::German || (choice == HubLanguage::Follow && hub_follow_german.load());
}
// True for every Latin-script Hub language: German shares the English layout and archive-name branches, and
// only the Hub's own wording differs (loc / tr).
inline bool hub_english() {
    const auto choice = hub_language.load();
    return choice == HubLanguage::English || choice == HubLanguage::German ||
           (choice == HubLanguage::Follow && (hub_follow_english.load() || hub_follow_german.load()));
}
// The English branch of a two-language choice, as German when the Hub is German.
inline const char *loc(const char *en) {
    return hub_german() ? hub_german_text(en) : en;
}
std::string hub_save_area(uint32_t jump_id, bool torna, const std::string &original);
inline const char *tr(const char *zh, const char *en) {
    return hub_english() ? loc(en) : zh;
}

// Existing save snapshots and notifications retain the original producer's strings.
// Translate only for presentation, matching complete phrases before shorter fragments.
struct HubPhrase {
    std::string_view original, english;
};
inline constexpr HubPhrase hub_phrases[] = {
    {"标题画面（仅读档模式）：双击或按 [A/Enter] 直接载入存档",
     "Load only. Double-click or press A / Enter to load."},
    {"当前界面不支持读档（请在主标题画面或自由探索时操作）",
     "Load from the title screen or during free exploration."},
    {"标题画面仅支持读档与管理槽位（无法新建或覆盖存盘）", "Load or manage slots only on the title screen."},
    {"支持新建/覆盖保存、双击无缝载入与一键返回标题",
     "Create or overwrite saves, double-click to load, or return to title."},
    {"ConduitRT Quick Hub 就绪", "Quick Hub ready"},
    {"该槽位不包含 irasavefile.sav", "Missing irasavefile.sav"},
    {"该槽位不包含 bf2savefile.sav", "Missing bf2savefile.sav"},
    {"当前场景状态不允许保存（请在自由探索时保存）", "Save during free exploration."},
    {"5 个自动槽位均已锁定，请解锁至少 1 个", "Unlock at least one of the five auto slots."},
    {"检测到未提交的存档写入缓存，请等待保存完成", "Pending save writes. Please wait."},
    {"按 [F2] 打开现代存档管理与玩家中枢", "Press F2 for saves, lessons and the World Codex."},
    {"写入 slots.json.tmp 失败", "Failed to write slots.json.tmp"},
    {"无法写入 slots.json.tmp", "Cannot write slots.json.tmp"},
    {"请检查游戏状态，必要时手动返回标题画面", "Check game state or return to title manually."},
    {"请先进入游戏大世界后再新建或覆盖存档", "Enter the game to create or overwrite saves."},
    {"可在上方自由开关脱战/切图/定时触发", "Choose battle, travel or timed saves above."},
    {"已保存至自动存档槽，正在返回主标题", "Saved to an autosave slot."},
    {"如已读档请手动返回标题点击「继续」", "If restored, select Continue on the title screen."},
    {"剧情或过场演出中禁止读取/保存存档", "Cannot save or load during a cutscene."},
    {"目标目录与存档目录重叠，已拒绝操作", "Destination overlaps save folder."},
    {"检测到未提交的写入缓存，已拒绝恢复", "Restore blocked by pending writes."},
    {"恢复前安全备份失败，已中止恢复: ", "Backup failed. Restore cancelled: "},
    {"请使用游戏内系统菜单返回标题画面", "Use the in-game menu to return to title."},
    {"手动存档与读前安全备份仍正常工作", "Manual saves and safety backups still work."},
    {"可直接触发游戏原生保存并写入槽位", "Ready to save."},
    {"剧情或过场演出中无法返回标题画面", "Cannot leave during a cutscene."},
    {"   ·   F4 可取消追踪", "   ·   F4 to clear"},
    {"（已备份原进度，正在自动载入）", " · Backed up progress, loading"},
    {"检测到存档正在写入，请稍候再试", "A save is in progress. Please wait."},
    {"请先进入游戏后再新建或覆盖存档", "Enter the game to create or overwrite saves."},
    {"当前游戏状态拒绝存盘或等待超时", "The game refused the save or timed out."},
    {"检测到存档正在提交，请稍候再试", "Committing save. Please wait."},
    {"佣兵团演出中禁止读取/保存存档", "Cannot save or load during a Merc Group event."},
    {"存档正在写入，请稍候再返回标题", "Wait until saving is complete."},
    {"当前场景状态不允许返回标题画面", "Cannot return to title now."},
    {"源槽位中未找到可恢复的存档文件", "No restorable saves found."},
    {"最终章 · 于是少年遇到了少女", "Final chapter"},
    {"目标槽位中未找到有效存档文件", "No valid save found in this slot."},
    {"（自动切换至黄金之国并载入）", " · Switching to Torna"},
    {"请先按 [L] 解锁后再删除", "Press L to unlock before deleting."},
    {"请先按 [L] 解锁后再覆盖", "Press L to unlock before overwriting."},
    {"（原生存档 + 场景缩略图）", " · Save and thumbnail"},
    {"正在执行后台保存任务，请稍候", "Save in progress. Please wait."},
    {"佣兵团演出中无法返回标题画面", "Cannot leave during a Merc Group event."},
    {"游戏正在提交存档，请稍候再试", "The game is saving. Try again later."},
    {"（请返回标题界面点击继续）", " · Select Continue on the title screen"},
    {"后台保存任务进行中，请稍候", "Saving in background. Please wait."},
    {"未找到可备份的玩家存档文件", "No saves available to back up."},
    {"第 7 章 · 崭新的利剑", "Chapter 7"},
    {"请回到当前地图的探索状态", "Return to the current area and try again."},
    {"保存至自动槽并返回...", "Saving before exit…"},
    {"（完成后自动返回主标题）", " · Returning to title after saving"},
    {"（写入原生存档与缩略图）", " · Writing save and thumbnail"},
    {"（自动切换至本篇并载入）", " · Switching to main story"},
    {"战斗中禁止读取/保存存档", "Cannot save or load during battle."},
    {"目录路径重叠，已拒绝恢复", "Restore blocked by overlapping folders."},
    {"黄金之国伊拉 · 二周目", "Torna · NG+"},
    {"第 2 章 · 机械人偶", "Chapter 2"},
    {"第 4 章 · 天之圣杯", "Chapter 4"},
    {"请等待当前保存任务完成", "Wait for the current save to finish."},
    {"正在返回标题画面...", "Returning to title…"},
    {"正在返回原版主标题画面", "Returning to the title screen."},
    {"请等待当前读档流程完成", "Wait for the current load to finish."},
    {"5 个自动槽位均已锁定", "All five autosave slots are locked."},
    {"战斗中无法返回标题画面", "Cannot leave during battle."},
    {"第 8 章 · 世界树", "Chapter 8"},
    {"无法载入黄金之国存档", "Cannot load Torna"},
    {"（防止误覆盖或删除）", " · Protected against changes"},
    {"（可重新覆盖或删除）", " · Can be overwritten or deleted"},
    {"剧情/过场中无法保存", "Cannot save during a cutscene."},
    {"可安全返回主标题画面", "Ready to return to title."},
    {"第 1 章 · 相遇", "Chapter 1"},
    {"第 3 章 · 战争", "Chapter 3"},
    {"第 5 章 · 枷锁", "Chapter 5"},
    {"第 6 章 · 伤痕", "Chapter 6"},
    {"标题画面仅支持读档", "Load only on the title screen"},
    {"请等待当前流程完成", "Wait for the current operation to finish."},
    {"正在载入存档...", "Loading save…"},
    {"当前已在主标题画面", "Already on the title screen."},
    {"第 9 章 · 雨", "Chapter 9"},
    {"无法返回标题画面", "Cannot return to title"},
    {"未启用热跳转钩子", "Quick return unavailable"},
    {"无法载入本篇存档", "Cannot load main story"},
    {"存档已恢复至磁盘", "Save restored"},
    {"当前无法返回标题", "Cannot return to title"},
    {"跳转未能自动完成", "Transition failed"},
    {"无法保存至自动槽", "Cannot autosave"},
    {"源存档目录不存在", "Source save folder missing."},
    {"源槽位目录不存在", "Source slot missing."},
    {" [载入前备份]", " [Pre-load]"},
    {"已取消采集导航", "Gathering pin cleared"},
    {"已恢复任务追踪", "Quest tracking resumed"},
    {"已设为采集目标", "Gathering target pinned"},
    {"双档 · 伊拉", "Dual · Torna"},
    {"双档 · 本篇", "Dual · Main story"},
    {"无效槽位 ID", "Invalid slot ID"},
    {"正在保存...", "Saving…"},
    {"已创建手动备份", "Manual backup created"},
    {"已删除历史备份", "Backup deleted"},
    {"已删除存档槽位", "Slot deleted"},
    {"已锁定存档槽位", "Slot locked"},
    {"已解锁存档槽位", "Slot unlocked"},
    {"已开启自动保存", "Autosave enabled"},
    {"已关闭自动保存", "Autosave disabled"},
    {"已刷新历史备份", "Backups refreshed"},
    {"自动保存已跳过", "Autosave skipped"},
    {"返回标题前保存", "Saved before exit"},
    {"战斗中无法保存", "Cannot save during battle."},
    {"自动 · 脱战", "Auto · Battle"},
    {"自动 · 切图", "Auto · Travel"},
    {"自动 · 定时", "Auto · Timer"},
    {" [手动备份]", " [Manual]"},
    {" [原生备份]", " [Original]"},
    {"暂时无法导航", "Navigation unavailable"},
    {"黄金之国伊拉", "Torna"},
    {"当前无法保存", "Cannot save now"},
    {"当前无法载入", "Cannot load now"},
    {"当前无法备份", "Cannot back up now"},
    {"手动备份失败", "Manual backup failed"},
    {"删除备份失败", "Could not delete backup"},
    {"自动保存完成", "Autosave complete"},
    {"快照写入失败", "Snapshot failed"},
    {"原生保存失败", "Game save failed"},
    {"跳转等待超时", "Transition timed out"},
    {" · 二周目", " · NG+"},
    {"正在保存中", "Save in progress"},
    {"跳转进行中", "Transition in progress"},
    {"载入进行中", "Loading"},
    {"载入前备份", "Pre-load backup"},
    {"槽位已锁定", "Slot locked"},
    {"存档槽位 ", "Slot "},
    {"自动保存 ", "Auto "},
    {"本地快照", "Local snapshot"},
    {"载入失败", "Load failed"},
    {"手动备份", "Manual backup"},
    {"删除失败", "Delete failed"},
    {" 份记录", " backups"},
    {"保存成功", "Saved"},
    {"自动保存", "Autosave"},
    {"区域 #", "Area #"},
    {"通关后", "Postgame"},
    {"共 ", "Total: "},
    {"本篇", "Main story"},
};
inline constexpr auto phrase_initials = [] {
    std::array<bool, 256> result{};
    for (const auto& p : hub_phrases)
        result[static_cast<unsigned char>(p.original.front())] = true;
    return result;
}();
inline std::string hub_message(std::string_view input) {
    if (!hub_english() || input.empty())
        return std::string(input);
    std::string out;
    out.reserve(input.size());
    while (!input.empty()) {
        // Skip numeric timestamps and ASCII identifiers without scanning the catalogue.
        if (!phrase_initials[static_cast<unsigned char>(input.front())]) {
            out.push_back(input.front());
            input.remove_prefix(1);
            continue;
        }
        bool matched = false;
        for (const auto &p : hub_phrases) {
            if (input.front() == p.original.front() && input.starts_with(p.original)) {
                out += loc(p.english.data()); // literals, so NUL-terminated
                input.remove_prefix(p.original.size());
                matched = true;
                break;
            }
        }
        if (!matched) {
            out.push_back(input.front());
            input.remove_prefix(1);
        }
    }
    return out;
}
} // namespace xc2::ui
