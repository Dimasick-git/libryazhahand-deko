#pragma once
#include "notification_kind.hpp"
#include <cJSON.h>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// Карточка с ходом работы: загрузка, установка, обновление. Программа пишет файл
//   config/ryazhahand/notifications/<Программа>-<имя>.progress
// с JSON {"title": "Название", "text": "1,2 из 3,4 ГБ", "progress": 35}, и поверх игры, пока файл есть, видны название,
// проценты и полоска. "progress" — 0–100, -1 — сколько всего, неизвестно; "type" — вид, как в .notify; "quiet": true —
// появиться сразу строкой и без звука (о работе уже сообщали). Файл пишут поверх прежнего, пока идёт работа — не реже раза
// в 10 с (даже без изменений), а в конце удаляют и присылают обычное .notify.
//
// Первые 8 с карточка раскрыта, потом сжимается в строку. Касание раскрывает её снова, касание раскрытой — убирает до
// конца этой работы: рядом остаётся <Программа>-<имя>.hidden, его прочтёт и следующий оверлей.
//
// Здесь только решения, без файлов и экрана: tests/progress_card.cpp проверяет их на ПК.
namespace tsl::progress {

    using u64 = std::uint64_t;

    inline constexpr std::string_view FILE_EXT = ".progress", MARK_EXT = ".hidden";

    inline constexpr u64 MS       = 1'000'000ULL, SECOND = 1000 * MS;
    inline constexpr u64 FADE     = 83 * MS;       // появление и уход — как у обычных уведомлений
    inline constexpr u64 SLIDE    = 150 * MS;      // раскрыть, сжать, подвинуть соседей
    inline constexpr u64 BAR      = 250 * MS;      // полоска едет к новому значению
    inline constexpr u64 SWEEP    = 1600 * MS;     // один проход бегущего отрезка (размер неизвестен)
    inline constexpr u64 OPEN     = 8 * SECOND;    // столько карточка раскрыта
    inline constexpr u64 SOUND    = 3 * SECOND;    // позже этого со звуком не появляться (было открыто окно)
    inline constexpr u64 ASK_TIME = 10 * SECOND;   // файл не меняется: сверять, пишут ли его вообще
    inline constexpr u64 DEAD     = 30 * SECOND;   // не пишут — программы уже нет

    inline constexpr int   MAX_CARDS = 3;
    inline constexpr float FULL_H = 88.f, SLIM_H = 48.f;   // высота раскрытой и сжатой, с отступом сверху

    constexpr float ease(float t) { return t < 0.5f ? 2 * t * t : -1 + (4 - 2 * t) * t; }

    // Число, которое за заданное время плавно приходит к новому значению
    struct Glide {
        float from = 0.f, to = 0.f;
        u64 start = 0, length = 0;

        void jump(float value) { from = to = value; length = 0; }
        void go(float value, u64 now, u64 time) {
            from = at(now);
            to = value;
            start = now;
            length = time;
        }
        float at(u64 now) const {
            if (!length || now >= start + length) return to;
            if (now <= start) return from;
            return from + (to - from) * ease(static_cast<float>(now - start) / static_cast<float>(length));
        }
        // Конец движения на экране ещё не нарисован
        bool moving(u64 drawn) const { return length && drawn < start + length; }
    };

    struct Content {
        std::string title, text;
        int percent = -1;
        bool quiet = false;
        NotificationKind kind = NotificationKind::Info;

        bool operator==(const Content&) const = default;
    };

    // false — файл ещё пишут, или это не то: на экране остаётся прежнее
    inline bool parse(const std::string& raw, Content& out) {
        cJSON* root = cJSON_ParseWithLength(raw.data(), raw.size());
        if (!root) return false;
        const auto text = [root](const char* key) -> std::string {
            const cJSON* value = cJSON_GetObjectItemCaseSensitive(root, key);
            std::string out = cJSON_IsString(value) && value->valuestring ? value->valuestring : "";
            std::replace_if(out.begin(), out.end(), [](char c) { return c == '\n' || c == '\r'; }, ' ');   // место — одна строка
            return out;
        };
        out.title = text("title");
        out.text = text("text");
        const cJSON* progress = cJSON_GetObjectItemCaseSensitive(root, "progress");
        out.percent = cJSON_IsNumber(progress) && progress->valuedouble >= 0
                        ? static_cast<int>(std::min(progress->valuedouble, 100.0)) : -1;
        out.quiet = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "quiet"));
        out.kind = notificationKindFromName(text("type"));
        if (out.kind == NotificationKind::Auto) out.kind = NotificationKind::Info;
        cJSON_Delete(root);
        return !out.title.empty();
    }

    struct Card {
        // Waiting — файл был ещё до этого оверлея: ждём, напишут ли в него. Hidden — убрали касанием.
        enum class State : std::uint8_t { Waiting, Shown, Leaving, Hidden };

        std::string file, raw;         // имя файла и его содержимое, как прочитано
        Content content;
        State state = State::Waiting;
        std::int64_t written = 0;      // время записи файла: только сравнивать с прошлым, на карте оно местное, не UTC
        u64 arrived = 0;               // когда файл увидели
        u64 quiet = 0;                 // сколько файл не переписывали
        u64 openUntil = 0;             // до этого времени раскрыта
        int missed = 0;                // проходов подряд без файла
        bool resumed = false;          // о работе уже сообщали (или шла до этого оверлея): без звука и сразу строкой
        bool placed = false;           // на экране уже была
        bool sound = false;            // появилась — проиграть звук
        bool saveMark = false;         // убрали касанием — записать .hidden
        Glide alpha, grow, open, bar;  // видна 0–1, занимает место 0–1, раскрыта 0–1, полоска 0–100
        bool iconTried = false;        // значок уже читали; новое название — читать заново
        std::unique_ptr<std::uint8_t[]> icon;   // значок программы (рисующему), нет — без значка

        float height(u64 now) const { return grow.at(now) * (SLIM_H + (FULL_H - SLIM_H) * open.at(now)); }
        bool moving(u64 drawn) const {
            return alpha.moving(drawn) || grow.moving(drawn) || open.moving(drawn) || bar.moving(drawn);
        }
        bool visible(u64 drawn) const {
            return state == State::Shown ||
                   ((state == State::Leaving || state == State::Hidden) && placed && (alpha.moving(drawn) || grow.moving(drawn)));
        }
    };

    class Board {
    public:
        // ── Фоновый поток: проход по папке ──────────────────────────────────────

        // Время записи нужно, только пока непонятно, пишут ли в файл
        bool wantsTime(std::string_view file) const {
            const Card* card = find(file);
            return !card || card->state == Card::State::Waiting || card->quiet >= ASK_TIME;
        }

        bool has(std::string_view file) const { return find(file); }

        // Содержимое файла. written — время записи (0 — не спрашивали), resumed — первый проход этого оверлея (файл мог
        // остаться от упавшей программы, показать его после новой записи), pass — сколько прошло с прошлого чтения
        void put(const std::string& file, const std::string& raw, std::int64_t written, bool resumed, u64 pass, u64 now) {
            Card* card = find(file);
            Content content;
            if (!card) {
                if (cards_.size() >= MAX_CARDS || !parse(raw, content) || !kindOn(content.kind)) return;
                card = &cards_.emplace_back();
                card->file = file;
                card->arrived = now;
                card->resumed = resumed || content.quiet;
                card->written = written;
                if (!resumed) show(*card, now);
                apply(*card, raw, std::move(content), now);
                return;
            }
            card->missed = 0;
            const bool changed = raw != card->raw && parse(raw, content);
            const bool rewritten = changed || (written && written != card->written);
            if (written) card->written = written;
            card->quiet = rewritten ? 0 : card->quiet + pass;
            if (changed) apply(*card, raw, std::move(content), now);
            if (!kindOn(card->content.kind)) {
                if (card->state == Card::State::Shown) leave(*card, Card::State::Leaving, now);
            } else if (rewritten && (card->state == Card::State::Waiting || card->state == Card::State::Leaving)) {
                show(*card, now);
            }
        }

        // Конец прохода: чьих файлов нет — уходят (два прохода подряд: файл могли переписывать). В dead — файлы, которые
        // давно никто не пишет.
        void sweep(const std::vector<std::string>& files, u64 now, std::vector<std::string>& dead) {
            for (size_t i = 0; i < cards_.size();) {
                Card& card = cards_[i];
                if (std::find(files.begin(), files.end(), card.file) != files.end()) card.missed = 0;
                else ++card.missed;
                const bool dying = card.quiet >= DEAD;
                if (dying) dead.push_back(card.file);
                const bool gone = dying || card.missed >= 2;
                if (gone && card.state == Card::State::Shown) leave(card, Card::State::Leaving, now);
                if (gone && (!onScreen_ || !card.visible(drawn_))) cards_.erase(cards_.begin() + i);
                else ++i;
            }
        }

        // Уведомления выключили: карточек нет, файлы остаются программам
        void clear() {
            if (cards_.empty()) return;
            cards_.clear();
            dirty_ = true;
        }

        // Убранные касанием: для них нужен файл .hidden, чтобы о них знал и следующий оверлей
        std::vector<std::string> marks() const {
            std::vector<std::string> out;
            for (const Card& card : cards_) if (card.saveMark) out.push_back(card.file);
            return out;
        }
        void markSaved(std::string_view file) { if (Card* card = find(file)) card->saveMark = false; }

        // Показанное изменилось с прошлого кадра — главный поток пора будить
        bool dirty() const { return dirty_ && (onScreen_ || shown()); }

        // Касание карточки (y — от верха первой). true — попали
        bool tap(float y, u64 now) {
            if (!onScreen_) return false;
            float top = 0.f;
            for (Card& card : cards_) {
                const float height = card.height(now);
                if (card.state == Card::State::Shown && y >= top && y < top + height) {
                    if (card.open.to > 0.f) {
                        leave(card, Card::State::Hidden, now);
                        card.saveMark = true;
                    } else {
                        card.openUntil = now + OPEN;
                        card.open.go(1.f, now, SLIDE);
                        dirty_ = true;
                    }
                    return true;
                }
                top += height;
            }
            return false;
        }

        // ── Главный поток: кадры поверх игры ────────────────────────────────────

        // Есть что показать, пока окно спрятано
        bool shown() const {
            return std::any_of(cards_.begin(), cards_.end(), [this](const Card& card) { return card.visible(drawn_); });
        }

        // Окно спрятали — карточки появляются; открыли — их не видно, верх окна занят его шапкой
        void setOnScreen(bool on, u64 now) {
            if (on == onScreen_) return;
            onScreen_ = on;
            drawn_ = 0;
            for (Card& card : cards_) {
                card.alpha.jump(0.f);
                card.grow.jump(0.f);
                card.bar.jump(card.bar.to);
                if (on && card.state == Card::State::Shown && card.placed) appear(card, now);
            }
        }
        bool onScreen() const { return onScreen_; }

        // Перед кадром: первое появление, сжатие по времени, ушедшие
        void tick(u64 now) {
            if (!onScreen_) return;
            for (size_t i = 0; i < cards_.size();) {
                Card& card = cards_[i];
                if (card.state == Card::State::Shown) {
                    if (!card.placed) {
                        card.placed = true;
                        card.sound = !card.resumed && now - card.arrived < SOUND;
                        card.openUntil = card.resumed ? 0 : now + OPEN;
                        card.open.jump(card.resumed ? 0.f : 1.f);
                        appear(card, now);
                    }
                    if (card.open.to > 0.f && now >= card.openUntil) card.open.go(0.f, now, SLIDE);
                } else if (card.state == Card::State::Leaving && !card.visible(drawn_)) {
                    cards_.erase(cards_.begin() + i);
                    continue;
                }
                ++i;
            }
        }

        bool empty() const { return cards_.empty(); }
        std::vector<Card>& cards() { return cards_; }
        const std::vector<Card>& cards() const { return cards_; }

        // Место, которое карточки занимают сверху: обычные уведомления встают под ними
        float offset(u64 now) const {
            float sum = 0.f;
            if (onScreen_) for (const Card& card : cards_) sum += card.height(now);
            return sum;
        }

        void drawn(u64 now) { drawn_ = now; dirty_ = false; }

        // Сколько до следующего кадра: 0 — что-то движется или изменилось
        u64 wait(u64 now) const {
            if (dirty_) return 0;
            u64 time = SECOND;
            for (const Card& card : cards_) {
                if (!card.visible(drawn_)) continue;
                if (card.moving(drawn_) || !card.placed) return 0;
                if (card.content.percent < 0) time = std::min(time, 40 * MS);
                if (card.open.to > 0.f) time = std::min(time, card.openUntil > now ? card.openUntil - now : 0);
            }
            return time;
        }

        // Какие виды сообщений включены (Настройки > Уведомления): info, success, warning, error
        const bool* kinds = nullptr;

    private:
        std::vector<Card> cards_;
        u64 drawn_ = 0;
        bool onScreen_ = false, dirty_ = false;

        bool kindOn(NotificationKind kind) const {
            return !kinds || kind > NotificationKind::Error || kinds[static_cast<int>(kind)];
        }

        const Card* find(std::string_view file) const {
            for (const Card& card : cards_) if (card.file == file) return &card;
            return nullptr;
        }
        Card* find(std::string_view file) { return const_cast<Card*>(static_cast<const Board*>(this)->find(file)); }

        void show(Card& card, u64 now) {
            card.state = Card::State::Shown;
            if (card.placed && onScreen_) appear(card, now);
            dirty_ = true;
        }

        void leave(Card& card, Card::State why, u64 now) {
            card.state = why;
            card.alpha.go(0.f, now, FADE);
            card.grow.go(0.f, now, SLIDE);
            dirty_ = true;
        }

        static void appear(Card& card, u64 now) {
            card.alpha.go(1.f, now, FADE);
            card.grow.go(1.f, now, SLIDE);
        }

        // Полоска вперёд едет, назад и на шаг в пару точек — сразу
        void apply(Card& card, const std::string& raw, Content&& content, u64 now) {
            const float to = static_cast<float>(std::max(content.percent, 0));
            if (onScreen_ && card.placed && card.content.percent >= 0 && to > card.bar.to + 1.f) card.bar.go(to, now, BAR);
            else card.bar.jump(to);
            if (!(content == card.content)) dirty_ = true;
            if (content.title != card.content.title) card.iconTried = false;   // в той же очереди пошла следующая игра
            card.raw = raw;
            card.content = std::move(content);
        }
    };
}
