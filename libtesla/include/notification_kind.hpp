#pragma once
#include <cctype>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>

// No libnx here: tests/notification_kind.cpp runs it on the PC.
namespace tsl {

    // What a notification is about. Settings > Notifications turns each of the first four on and off, so every
    // message has a kind: named by its sender (the "type" key of a .notify file, the last argument of
    // show/showNow) or, with Auto, found by the words of its title and text. Always: shown whatever is off.
    enum class NotificationKind : std::uint8_t { Info = 0, Success = 1, Warning = 2, Error = 3, Auto = 4, Always = 5 };

    // "info", "success", "warning", "error"; anything else is Auto
    inline NotificationKind notificationKindFromName(std::string_view name) {
        if (name == "info")    return NotificationKind::Info;
        if (name == "success") return NotificationKind::Success;
        if (name == "warning") return NotificationKind::Warning;
        if (name == "error")   return NotificationKind::Error;
        return NotificationKind::Auto;
    }

    namespace kind_words {

        // Lower case for Latin and Cyrillic, enough to look words up in
        inline std::string foldCase(std::string_view s) {
            std::string out(s);
            for (size_t i = 0; i < out.size(); ++i) {
                const std::uint8_t c = static_cast<std::uint8_t>(out[i]);
                if (c >= 'A' && c <= 'Z') out[i] = static_cast<char>(c + 0x20);
                else if (c == 0xD0 && i + 1 < out.size()) {
                    const std::uint8_t d = static_cast<std::uint8_t>(out[i + 1]);
                    if (d >= 0x90 && d <= 0x9F)      { out[i + 1] = static_cast<char>(d + 0x20); }                    // А-П
                    else if (d >= 0xA0 && d <= 0xAF) { out[i] = '\xD1'; out[i + 1] = static_cast<char>(d - 0x20); }   // Р-Я
                    else if (d >= 0x80 && d <= 0x8F) { out[i] = '\xD1'; out[i + 1] = static_cast<char>(d + 0x10); }   // Ё, Є, І, Ї
                    ++i;
                }
            }
            return out;
        }

        // Finds a word that starts with one of the stems (a "|"-separated list). A stem with "$" is a participle: the noun
        // with the same beginning doesn't count ("обновлено", but not "обновления"; "оновлено", but not "оновлення").
        // `negated`: whether "not" stands right before the word. `skipNone`: a word after "no" / "without" / "0" doesn't
        // count ("0 errors").
        inline bool findStem(const std::string& text, std::string_view stems, bool skipNone, bool* negated = nullptr) {
            const auto endsWith = [&](size_t pos, std::string_view word) {
                if (pos < word.size() || text.compare(pos - word.size(), word.size(), word) != 0) return false;
                const size_t before = pos - word.size();
                return before == 0 || !(static_cast<std::uint8_t>(text[before - 1]) >= 0x80 || isalnum(static_cast<std::uint8_t>(text[before - 1])));
            };
            for (size_t from = 0; from < stems.size();) {
                size_t to = stems.find('|', from);
                if (to == std::string_view::npos) to = stems.size();
                std::string_view stem = stems.substr(from, to - from);
                const bool participle = stem.ends_with('$');
                if (participle) stem.remove_suffix(1);
                for (size_t pos = text.find(stem); pos != std::string::npos; pos = text.find(stem, pos + 1)) {
                    if (pos > 0) {
                        const std::uint8_t before = static_cast<std::uint8_t>(text[pos - 1]);
                        if (before >= 0x80 || isalnum(before)) continue;   // the middle of a word
                    }
                    if (participle && (text.compare(pos + stem.size(), 2, "и") == 0 || text.compare(pos + stem.size(), 2, "н") == 0)) continue;
                    if (skipNone) {
                        bool none = false;
                        for (const std::string_view word : {"no ", "without ", "0 ", "без ", "нет ", "немає "})
                            none = none || endsWith(pos, word);
                        if (none) continue;
                    }
                    if (negated) {
                        *negated = false;
                        for (const std::string_view word : {"not ", "не ", "wasn't ", "isn't "})
                            *negated = *negated || endsWith(pos, word);
                    }
                    return true;
                }
                from = to + 1;
            }
            return false;
        }

    }

    // The kind of a message whose sender didn't name one: by its words in English, Russian and Ukrainian (packages and
    // overlays write in these). Errors go first ("Update failed, restored the old version" is an error).
    inline NotificationKind detectNotificationKind(std::string_view title, std::string_view text) {
        const std::string all = kind_words::foldCase(std::string(title) + "\n" + std::string(text));
        static constexpr std::string_view errors =
            "error|err:|fail|crash|panic|corrupt|broken|damaged|not found|does not exist|doesn't exist|cannot|can't|couldn't|"
            "could not|unable|denied|invalid|missing|mismatch|incomplete|ошибк|ошибок|сбой|сбоя|не удал|не найд|не существ|не смог|"
            "не может|не получ|поврежд|зависл|неверн|отказ|несовпад|не совпад|прервал|помилк|помилок|збій|не вдал|не знайд|"
            "не існу|не зміг|не може|пошкодж|завис$|відмов|невірн";
        static constexpr std::string_view warnings =
            "warning|warn:|caution|attention|danger|careful|not enough|incompatib|unsupported|not supported|deprecated|outdated|"
            "low battery|low space|too low|too high|too hot|overheat|throttl|внимани|осторожн|предупрежд|опасн|недостаточн|"
            "не хватает|мало памяти|мало места|несовместим|не поддерж|устарел|перегрев|разряж|увага|обережн|попередж|небезпеч|"
            "недостатн|бракує|несумісн|не підтрим|застар|перегрів|розрядж";
        static constexpr std::string_view successes =
            "success|complete|finished|done|installed|uninstalled|updated|restored|saved|applied|removed|deleted|copied|created|"
            "downloaded|synced|ready|успеш|успех|готов$|завершен$|завершён|завершил|выполнен$|установлен$|переустановлен$|"
            "обновлен$|обновлён|восстановлен$|сохранен$|сохранён|применен$|применён|удален$|удалён|скопирован$|создан$|загружен$|"
            "скачан$|синхронизирован$|очищен$|успіш|успіх|виконан$|завершено|встановлен$|оновлен$|відновлен$|збережен$|"
            "застосован$|видален$|скопійован$|створен$|завантажен$|синхронізован$";
        if (kind_words::findStem(all, errors, true)) return NotificationKind::Error;
        if (kind_words::findStem(all, warnings, true)) return NotificationKind::Warning;
        bool negated = false;
        if (kind_words::findStem(all, successes, true, &negated)) return negated ? NotificationKind::Error : NotificationKind::Success;
        return NotificationKind::Info;
    }

}
