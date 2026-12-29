#include "ohmymeme/text_observer.h"

#include <chrono>
#include <iostream>
#include <vector>

namespace {

ohmymeme::InputTarget target(std::string key, std::wstring text) {
    ohmymeme::InputTarget result;
    result.kind = ohmymeme::InputClientKind::qq;
    result.process_id = 10;
    result.window = 20;
    result.element_key = std::move(key);
    result.supported = true;
    result.text = std::move(text);
    result.edit_rect = {0, 0, 100, 60};
    return result;
}

}  // namespace

int main() {
    using Clock = ohmymeme::TextObserver::Clock;
    using Time = Clock::time_point;
    const Time start{};
    std::vector<ohmymeme::TextSnapshot> recommendations;
    int hidden = 0;
    ohmymeme::TextObserver observer(
        [&](const auto& snapshot) { recommendations.push_back(snapshot); },
        [&] { ++hidden; });

    observer.update(target("10:1", L""), start);
    observer.update(target("10:1", L"我之前也是"),
                    start + std::chrono::milliseconds(10));
    observer.poll(start + std::chrono::milliseconds(400));
    if (!recommendations.empty()) {
        std::cerr << "generic sentence triggered a recommendation\n";
        return 1;
    }

    observer.update(target("10:1", L"我之前也是谢谢"),
                    start + std::chrono::milliseconds(500));
    observer.poll(start + std::chrono::milliseconds(799));
    if (!recommendations.empty()) return 2;
    observer.poll(start + std::chrono::milliseconds(800));
    if (recommendations.size() != 1 ||
        recommendations.back().text != L"谢谢" ||
        recommendations.back().revision != 1) {
        std::cerr << "completed thanks phrase did not trigger once\n";
        return 3;
    }

    observer.update(target("10:1", L"我之前也是谢谢你"),
                    start + std::chrono::milliseconds(850));
    observer.poll(start + std::chrono::milliseconds(1200));
    if (recommendations.size() != 1) {
        std::cerr << "ordinary suffix repeated the previous phrase\n";
        return 4;
    }

    observer.clear();
    observer.update(target("10:2", L""),
                    start + std::chrono::milliseconds(1300));
    observer.update(target("10:2", L"别哭了"),
                    start + std::chrono::milliseconds(1350));
    observer.poll(start + std::chrono::milliseconds(1650));
    if (recommendations.size() != 2 ||
        recommendations.back().text != L"别哭了") {
        std::cerr << "comfort phrase did not trigger\n";
        return 5;
    }
    observer.update(target("10:2", L"别哭了，还是有很多人关"),
                    start + std::chrono::milliseconds(1700));
    observer.poll(start + std::chrono::milliseconds(2050));
    if (recommendations.size() != 2) {
        std::cerr << "long sentence repeated comfort recommendation\n";
        return 6;
    }
    observer.update(target("10:2", L"别哭了，还是有很多人关心"),
                    start + std::chrono::milliseconds(2100));
    observer.poll(start + std::chrono::milliseconds(2400));
    if (recommendations.size() != 3 ||
        recommendations.back().text != L"关心") {
        std::cerr << "care milestone did not replace the prior query\n";
        return 7;
    }
    observer.update(target("10:2", L"别哭了，还是有很多人关心你的"),
                    start + std::chrono::milliseconds(2450));
    observer.poll(start + std::chrono::milliseconds(2800));
    if (recommendations.size() != 3) {
        std::cerr << "care suffix triggered repeatedly\n";
        return 8;
    }

    observer.update(target("10:2", L"别哭了，还是有很多人关"),
                    start + std::chrono::milliseconds(2850));
    observer.update(target("10:2", L"别哭了，还是有很多人关心"),
                    start + std::chrono::milliseconds(2900));
    observer.poll(start + std::chrono::milliseconds(3200));
    if (recommendations.size() != 4 ||
        recommendations.back().text != L"关心") {
        std::cerr << "deleted phrase could not trigger after retyping\n";
        return 9;
    }

    observer.clear();
    observer.update(target("10:3", L""),
                    start + std::chrono::milliseconds(3300));
    observer.update(target("10:3", L"？"),
                    start + std::chrono::milliseconds(3350));
    observer.poll(start + std::chrono::milliseconds(3650));
    if (recommendations.size() != 5 ||
        recommendations.back().text != L"疑问") {
        std::cerr << "question punctuation did not trigger\n";
        return 10;
    }
    observer.update(target("10:3", L"？？？"),
                    start + std::chrono::milliseconds(3700));
    observer.poll(start + std::chrono::milliseconds(4050));
    if (recommendations.size() != 5) {
        std::cerr << "continuous question marks triggered repeatedly\n";
        return 11;
    }

    observer.clear();
    observer.update(target("10:4", L""),
                    start + std::chrono::milliseconds(4100));
    observer.update(target("10:4", L"!"),
                    start + std::chrono::milliseconds(4150));
    observer.poll(start + std::chrono::milliseconds(4450));
    observer.update(target("10:4", L"!……"),
                    start + std::chrono::milliseconds(4500));
    observer.poll(start + std::chrono::milliseconds(4800));
    observer.update(target("10:4", L"!……？！"),
                    start + std::chrono::milliseconds(4850));
    observer.poll(start + std::chrono::milliseconds(5150));
    if (recommendations.size() != 8 ||
        recommendations.at(5).text != L"惊讶" ||
        recommendations.at(6).text != L"无语" ||
        recommendations.at(7).text != L"震惊疑问") {
        std::cerr << "punctuation intent normalization failed\n";
        return 12;
    }

    observer.clear();
    observer.update(target("10:5", L""),
                    start + std::chrono::milliseconds(5200));
    observer.update(target("10:5", L"真的吗"),
                    start + std::chrono::milliseconds(5250));
    observer.poll(start + std::chrono::milliseconds(5550));
    observer.update(target("10:5", L"真的吗？"),
                    start + std::chrono::milliseconds(5600));
    observer.poll(start + std::chrono::milliseconds(5950));
    if (recommendations.size() != 9 ||
        recommendations.back().text != L"真的吗") {
        std::cerr << "adjacent question intent was not deduplicated\n";
        return 13;
    }

    observer.update(target("11:6", L"已有的晚安"),
                    start + std::chrono::milliseconds(6000));
    observer.poll(start + std::chrono::milliseconds(6400));
    if (recommendations.size() != 9 || hidden == 0) {
        std::cerr << "new target scanned historical text or stayed visible\n";
        return 14;
    }
    observer.update(target("11:6", L"已有的晚安抱抱"),
                    start + std::chrono::milliseconds(6450));
    observer.poll(start + std::chrono::milliseconds(6750));
    if (recommendations.size() != 10 ||
        recommendations.back().text != L"抱抱") {
        std::cerr << "new target incremental phrase did not trigger\n";
        return 15;
    }

    auto unsupported = target("11:6", L"抱抱");
    unsupported.supported = false;
    observer.update(unsupported, start + std::chrono::milliseconds(6800));
    observer.poll(start + std::chrono::milliseconds(7200));
    if (recommendations.size() != 10 || hidden < 2) {
        std::cerr << "unsupported target did not clear pending UI\n";
        return 16;
    }

    observer.clear();
    observer.update(target("12:7", L""),
                    start + std::chrono::milliseconds(7300));
    observer.update(target("12:7", L"谢谢\n"),
                    start + std::chrono::milliseconds(7350));
    observer.poll(start + std::chrono::milliseconds(7650));
    if (recommendations.size() != 11 ||
        recommendations.back().text != L"谢谢") {
        std::cerr << "trailing UIA line break blocked phrase matching\n";
        return 17;
    }

    observer.clear();
    observer.update(target("13:8", L"\n"),
                    start + std::chrono::milliseconds(7700));
    observer.update(target("13:8", L"x\n"),
                    start + std::chrono::milliseconds(7750));
    observer.update(target("13:8", L"xi\n"),
                    start + std::chrono::milliseconds(7800));
    observer.update(target("13:8", L"xiexie\n"),
                    start + std::chrono::milliseconds(7850));
    observer.update(target("13:9", L"谢谢\n"),
                    start + std::chrono::milliseconds(7900));
    observer.poll(start + std::chrono::milliseconds(8200));
    if (recommendations.size() != 12 ||
        recommendations.back().text != L"谢谢") {
        std::cerr << "IME composition replacement did not trigger phrase\n";
        return 18;
    }

    std::vector<ohmymeme::TextSnapshot> dynamic_recommendations;
    ohmymeme::TextObserver dynamic_observer(
        [&](const auto& snapshot) { dynamic_recommendations.push_back(snapshot); },
        [] {}, std::chrono::milliseconds(300), [] {
            return std::vector<ohmymeme::VocabularyEntry>{
                {L"laughing", L"laugh", 99, 0.95F}};
        });
    dynamic_observer.update(target("14:10", L""),
                            start + std::chrono::milliseconds(8300));
    dynamic_observer.update(target("14:10", L"laughing"),
                            start + std::chrono::milliseconds(8350));
    dynamic_observer.poll(start + std::chrono::milliseconds(8650));
    dynamic_observer.update(target("14:10", L"laughing ordinary text"),
                            start + std::chrono::milliseconds(8700));
    dynamic_observer.poll(start + std::chrono::milliseconds(9050));
    if (dynamic_recommendations.size() != 1 ||
        dynamic_recommendations.front().text != L"laughing") {
        std::cerr << "dynamic vocabulary trigger failed\n";
        return 19;
    }
    dynamic_observer.clear();
    dynamic_observer.update(target("14:10", L""),
                            start + std::chrono::milliseconds(9100));
    dynamic_observer.update(target("14:10", L"谢谢"),
                            start + std::chrono::milliseconds(9150));
    dynamic_observer.poll(start + std::chrono::milliseconds(9450));
    if (dynamic_recommendations.size() != 2 ||
        dynamic_recommendations.back().text != L"谢谢") {
        std::cerr << "static fallback was blocked by incomplete dynamic vocabulary\n";
        return 20;
    }
    std::vector<ohmymeme::TextSnapshot> strategy_recommendations;
    const auto low_confidence_vocabulary = [] {
        return std::vector<ohmymeme::VocabularyEntry>{
            {L"低置信网络词", L"network", 88, 0.55F}};
    };
    ohmymeme::TextObserver conservative_observer(
        [&](const auto& snapshot) { strategy_recommendations.push_back(snapshot); },
        [] {}, std::chrono::milliseconds(300), low_confidence_vocabulary,
        ohmymeme::SuggestionTriggerStrategy::conservative);
    conservative_observer.update(target("15:11", L""),
                                 start + std::chrono::milliseconds(9500));
    conservative_observer.update(target("15:11", L"低置信网络词"),
                                 start + std::chrono::milliseconds(9550));
    conservative_observer.poll(start + std::chrono::milliseconds(9850));
    if (!strategy_recommendations.empty()) {
        std::cerr << "conservative strategy accepted weak dynamic trigger\n";
        return 21;
    }
    ohmymeme::TextObserver aggressive_observer(
        [&](const auto& snapshot) { strategy_recommendations.push_back(snapshot); },
        [] {}, std::chrono::milliseconds(300), low_confidence_vocabulary,
        ohmymeme::SuggestionTriggerStrategy::aggressive);
    aggressive_observer.update(target("16:12", L""),
                               start + std::chrono::milliseconds(9900));
    aggressive_observer.update(target("16:12", L"低置信网络词"),
                               start + std::chrono::milliseconds(9950));
    aggressive_observer.poll(start + std::chrono::milliseconds(10250));
    if (strategy_recommendations.size() != 1 ||
        strategy_recommendations.back().text != L"低置信网络词") {
        std::cerr << "aggressive strategy rejected weak dynamic trigger\n";
        return 22;
    }
    return 0;
}
