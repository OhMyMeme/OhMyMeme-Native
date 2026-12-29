#include "ohmymeme/default_suggestion_dictionary.h"

#include <array>
#include <set>
#include <string_view>

namespace ohmymeme {
namespace {

struct IntentSeed {
    std::wstring_view intent;
    std::array<std::wstring_view, 5> phrases;
};

constexpr std::array<IntentSeed, 60> kIntentSeeds{{
    {L"thanks", {L"谢谢", L"多谢", L"感谢", L"辛苦啦", L"蟹蟹"}},
    {L"laugh", {L"笑死", L"笑不活了", L"绷不住了", L"太好笑了", L"乐死我了"}},
    {L"happy", {L"开心", L"好耶", L"芜湖", L"美滋滋", L"爽到了"}},
    {L"sad", {L"难过", L"想哭", L"破防了", L"泪目", L"心碎了"}},
    {L"comfort", {L"别难过", L"没事的", L"不哭", L"会好起来", L"抱抱你"}},
    {L"hug", {L"抱抱", L"贴贴", L"摸摸头", L"抱一下", L"给你拥抱"}},
    {L"care", {L"注意身体", L"早点休息", L"记得吃饭", L"别熬夜", L"多喝水"}},
    {L"confirmation", {L"收到", L"明白", L"好的", L"妥了", L"安排"}},
    {L"greeting", {L"你好", L"早安", L"晚上好", L"哈喽", L"好久不见"}},
    {L"goodbye", {L"再见", L"拜拜", L"晚安", L"回头聊", L"溜了溜了"}},
    {L"question", {L"真的吗", L"什么情况", L"怎么回事", L"你确定吗", L"满头问号"}},
    {L"surprise", {L"震惊", L"我去", L"不会吧", L"离谱", L"惊呆了"}},
    {L"silence", {L"无语", L"沉默", L"一言难尽", L"我真的会谢", L"汗流浃背"}},
    {L"angry", {L"生气", L"气死了", L"火大", L"烦死了", L"真下头"}},
    {L"agreement", {L"同意", L"赞同", L"确实", L"说得对", L"加一"}},
    {L"refusal", {L"拒绝", L"不行", L"不要", L"达咩", L"婉拒了"}},
    {L"apology", {L"对不起", L"抱歉", L"我的锅", L"我错了", L"不好意思"}},
    {L"celebrate", {L"恭喜", L"太强了", L"赢麻了", L"封神了", L"牛哇"}},
    {L"praise", {L"真棒", L"厉害了", L"有东西", L"绝绝子", L"太优秀了"}},
    {L"encourage", {L"加油", L"冲冲冲", L"你可以的", L"稳住", L"支棱起来"}},
    {L"urge", {L"催一下", L"快点啦", L"搞快点", L"进度如何", L"等你好久"}},
    {L"wait", {L"等等", L"稍等", L"等我一下", L"马上来", L"别急"}},
    {L"busy", {L"在忙", L"忙着呢", L"稍后回复", L"有点忙", L"晚点说"}},
    {L"invite", {L"一起来", L"约一个", L"出来玩", L"组队吗", L"带我一个"}},
    {L"accept", {L"可以啊", L"没问题", L"我来", L"就这么定", L"成交"}},
    {L"hesitate", {L"我想想", L"再看看", L"不太确定", L"有点纠结", L"让我考虑"}},
    {L"awkward", {L"好尴尬", L"脚趾抠地", L"社死了", L"尬住了", L"救命好尬"}},
    {L"shy", {L"害羞", L"不好意思啦", L"脸红了", L"怪不好意思", L"羞死了"}},
    {L"proud", {L"骄傲", L"我真厉害", L"小得意", L"拿捏了", L"轻松搞定"}},
    {L"tease", {L"逗你玩", L"开个玩笑", L"就这", L"急了急了", L"你细品"}},
    {L"sarcasm", {L"阴阳怪气", L"真有你的", L"可太厉害了", L"你说得都对", L"好棒棒哦"}},
    {L"disbelief", {L"我不信", L"骗谁呢", L"真的假的", L"不可能吧", L"你逗我呢"}},
    {L"confused", {L"看不懂", L"没懂", L"啥意思", L"迷惑行为", L"脑子宕机"}},
    {L"helpless", {L"没办法", L"无奈了", L"随便吧", L"摆烂了", L"累了毁灭吧"}},
    {L"tired", {L"好累", L"困死了", L"不想动", L"人麻了", L"电量不足"}},
    {L"hungry", {L"饿了", L"想吃饭", L"干饭时间", L"馋了", L"炫饭去"}},
    {L"sleepy", {L"困了", L"想睡觉", L"眼睛睁不开", L"睡了睡了", L"梦里见"}},
    {L"fear", {L"害怕", L"有点慌", L"瑟瑟发抖", L"救命", L"吓死我了"}},
    {L"panic", {L"完了", L"出大事了", L"寄了", L"要凉了", L"怎么办啊"}},
    {L"relief", {L"放心了", L"还好还好", L"虚惊一场", L"稳了", L"松口气"}},
    {L"expect", {L"期待", L"等不及了", L"蹲一个", L"坐等", L"搓手期待"}},
    {L"curious", {L"好奇", L"想知道", L"细说", L"展开讲讲", L"让我康康"}},
    {L"approve", {L"通过", L"准了", L"可以可以", L"认可", L"这波可以"}},
    {L"disapprove", {L"不赞成", L"不太行", L"有问题", L"不妥", L"这波不行"}},
    {L"remind", {L"提醒一下", L"别忘了", L"记得哦", L"友情提示", L"敲黑板"}},
    {L"ask_help", {L"帮帮我", L"求助", L"救一下", L"江湖救急", L"拜托了"}},
    {L"offer_help", {L"我来帮你", L"需要帮忙吗", L"交给我", L"我能搞定", L"有事叫我"}},
    {L"congratulate", {L"祝贺", L"好消息", L"喜大普奔", L"普天同庆", L"值得庆祝"}},
    {L"birthday", {L"生日快乐", L"生快", L"祝你生日快乐", L"又长一岁", L"生日大吉"}},
    {L"festival", {L"节日快乐", L"新年快乐", L"过节啦", L"节日大吉", L"一起庆祝"}},
    {L"love", {L"爱你", L"喜欢你", L"比心", L"么么哒", L"爱了爱了"}},
    {L"miss", {L"想你了", L"好想你", L"想见你", L"甚是想念", L"念念不忘"}},
    {L"jealous", {L"羡慕", L"酸了", L"慕了慕了", L"柠檬了", L"我也想要"}},
    {L"disgust", {L"嫌弃", L"咦惹", L"退退退", L"看不下去", L"辣眼睛"}},
    {L"plead", {L"求求了", L"拜托拜托", L"给个机会", L"球球你", L"行行好"}},
    {L"forgive", {L"原谅你了", L"没关系", L"算了算了", L"下不为例", L"这次算了"}},
    {L"complain", {L"吐槽一下", L"受不了了", L"太难了", L"什么鬼", L"离大谱"}},
    {L"show_off", {L"秀一下", L"看我的", L"小露一手", L"展示成果", L"我可太会了"}},
    {L"facepalm", {L"捂脸", L"没眼看", L"扶额", L"眼前一黑", L"不忍直视"}},
    {L"watch", {L"吃瓜", L"围观", L"前排", L"搬个板凳", L"静静看戏"}},
}};

constexpr std::array<std::wstring_view, 10> kStandardPatterns{
    L"{}", L"真的{}", L"太{}了", L"有点{}", L"我现在{}", L"这下{}",
    L"就是{}", L"突然{}", L"感觉{}", L"必须{}"};

constexpr std::array<std::wstring_view, 34> kAliasPatterns{
    L"{}!", L"{}！", L"{}。", L"{}~", L"{}～", L"{}啊", L"{}呀", L"{}啦",
    L"{}咯", L"{}呢", L"{}吧", L"{}哦", L"{}呜呜", L"{}哈哈", L"{}x1",
    L"{}x2", L"{}+1", L"我可太{}了", L"这也太{}了", L"谁懂啊{}", L"就是说{}",
    L"属于是{}", L"主打一个{}", L"直接{}", L"狠狠{}", L"在线{}", L"当场{}",
    L"立刻{}", L"马上{}", L"今日份{}", L"本人大写的{}", L"救命真的{}",
    L"怎么会这么{}", L"不是吧居然{}"};

std::wstring format_phrase(std::wstring_view pattern,
                           std::wstring_view phrase) {
    std::wstring value(pattern);
    const auto marker = value.find(L"{}");
    if (marker != std::wstring::npos) {
        value.replace(marker, 2, phrase);
    }
    return value;
}

}  // namespace

DefaultSuggestionDictionary build_default_suggestion_dictionary() {
    DefaultSuggestionDictionary dictionary;
    dictionary.version = "2026.08.v1";
    dictionary.intent_count = kIntentSeeds.size();
    std::set<std::pair<std::wstring, std::wstring>> seen;
    for (const auto& seed : kIntentSeeds) {
        for (const auto phrase : seed.phrases) {
            for (const auto pattern : kStandardPatterns) {
                auto value = format_phrase(pattern, phrase);
                if (seen.emplace(value, std::wstring(seed.intent)).second) {
                    dictionary.entries.push_back(
                        {std::move(value), std::wstring(seed.intent), false});
                    ++dictionary.standard_phrase_count;
                }
            }
            for (const auto pattern : kAliasPatterns) {
                auto value = format_phrase(pattern, phrase);
                if (seen.emplace(value, std::wstring(seed.intent)).second) {
                    dictionary.entries.push_back(
                        {std::move(value), std::wstring(seed.intent), true});
                    ++dictionary.alias_count;
                }
            }
        }
    }
    return dictionary;
}

}  // namespace ohmymeme
