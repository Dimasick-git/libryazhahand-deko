// Карточка с ходом работы без консоли: файлы и время подставные.
#include "../libtesla/include/progress_card.hpp"
#include <cstdio>
#include <set>

using namespace tsl::progress;

static int failed = 0, checks = 0;
static const char* scene = "";
#define CHECK(what) do { ++checks; if (!(what)) { ++failed; std::printf("FAIL %s: %s (line %d)\n", scene, #what, __LINE__); } } while (0)

struct Console {
    Board board;
    u64 now = 100 * SECOND;
    struct File { std::string raw; std::int64_t written; };
    std::vector<std::pair<std::string, File>> files;
    std::set<std::string> marks;
    std::vector<std::string> removed;
    bool first = true;
    int frames = 0, sounds = 0;

    // Время записи на карте памяти — местное (UTC+3), с часами консоли не сходится
    std::int64_t clock() const { return static_cast<std::int64_t>(now / SECOND) + 3 * 3600; }
    void write(const std::string& name, const std::string& raw) {
        for (auto& f : files) if (f.first == name) { f.second = {raw, clock()}; return; }
        files.push_back({name, {raw, clock()}});
    }
    void erase(const std::string& name) {
        std::erase_if(files, [&](const auto& f) { return f.first == name; });
    }
    // Проход фонового потока
    void scan(u64 pass = 600 * MS) {
        std::vector<std::string> seen, dead;
        for (const auto& [name, file] : files) {
            if (marks.count(name)) continue;
            seen.push_back(name);
            const std::int64_t written = board.wantsTime(name) ? file.written : 0;
            board.put(name, file.raw, written, first, pass, now);
        }
        board.sweep(seen, now, dead);
        for (const auto& name : dead) { erase(name); removed.push_back(name); }
        for (const auto& name : board.marks()) { marks.insert(name); board.markSaved(name); }
        std::erase_if(marks, [&](const auto& m) {
            return std::none_of(files.begin(), files.end(), [&](const auto& f) { return f.first == m; });
        });
        first = false;
    }
    // Главный поток: кадры, пока есть что рисовать; между ними он спит, сколько разрешено
    void run(u64 time) {
        const u64 end = now + time;
        u64 nextScan = now + 600 * MS;
        while (now < end) {
            u64 sleep = end - now;
            if (board.onScreen() && board.shown()) {
                board.tick(now);
                for (Card& card : board.cards()) if (card.sound) { card.sound = false; ++sounds; }
                board.drawn(now);
                ++frames;
                sleep = std::max<u64>(board.wait(now), 16 * MS);
            }
            now = std::min({now + sleep, end, nextScan});
            if (now == nextScan) { scan(); nextScan += 600 * MS; }
        }
    }
    const Card* card(int i = 0) const { return i < static_cast<int>(board.cards().size()) ? &board.cards()[i] : nullptr; }
};

static std::string json(const char* title, const char* text, int progress, const char* extra = "") {
    char out[256];
    std::snprintf(out, sizeof out, "{\"title\":\"%s\",\"text\":\"%s\",\"progress\":%d%s}", title, text, progress, extra);
    return out;
}

static const std::string A = "RyazhaHome-a.progress", B = "RyazhaHome-b.progress";

int main() {
    {
        scene = "содержимое файла";
        Content c;
        CHECK(parse(json("Игра", "1 из 3 ГБ", 35), c) && c.title == "Игра" && c.text == "1 из 3 ГБ" && c.percent == 35);
        CHECK(parse(json("Игра", "", 250), c) && c.percent == 100);
        CHECK(parse(json("Игра", "", -1), c) && c.percent == -1);
        CHECK(parse("{\"title\":\"Игра\"}", c) && c.percent == -1 && c.text.empty());
        CHECK(parse("{\"title\":\"Игра\",\"progress\":41.9}", c) && c.percent == 41);
        CHECK(parse(json("Игра", "", 1, ",\"type\":\"warning\""), c) && c.kind == tsl::NotificationKind::Warning);
        CHECK(!c.quiet && parse(json("Игра", "", 1, ",\"quiet\":true"), c) && c.quiet);
        CHECK(!parse("", c));
        CHECK(!parse("{\"title\":\"Иг", c));
        CHECK(!parse("{\"text\":\"без названия\"}", c));
        CHECK(!parse("null", c));
    }
    {
        scene = "загрузка от начала до конца";
        Console s;
        s.scan();                                       // оверлей уже работает
        s.board.setOnScreen(true, s.now);
        s.write(A, json("Игра", "0 из 3 ГБ", 0));
        s.scan();
        CHECK(s.board.shown());
        s.run(500 * MS);
        CHECK(s.card() && s.card()->alpha.at(s.now) == 1.f && s.card()->height(s.now) == FULL_H);
        CHECK(s.sounds == 1);
        CHECK(s.board.offset(s.now) == FULL_H);
        for (int i = 1; i <= 20; ++i) { s.write(A, json("Игра", "ещё", i * 4)); s.run(SECOND); }
        CHECK(s.sounds == 1);
        CHECK(s.card()->height(s.now) == SLIM_H);       // через 8 с сжалась
        CHECK(s.card()->content.percent == 80 && s.card()->bar.at(s.now) == 80.f);
        CHECK(s.frames < 20 * 25);                      // рисует не каждый кадр экрана
        s.erase(A);
        s.run(3 * SECOND);
        CHECK(!s.board.shown() && !s.card() && s.board.offset(s.now) == 0.f);
    }
    {
        scene = "полоска вперёд едет, назад сразу";
        Console s;
        s.scan();
        s.board.setOnScreen(true, s.now);
        s.write(A, json("Игра", "", 10));
        s.scan();
        s.run(SECOND);
        s.write(A, json("Игра", "", 60));
        s.scan();
        CHECK(s.card()->bar.at(s.now) == 10.f && s.board.wait(s.now) == 0);
        CHECK(s.card()->bar.at(s.now + BAR / 2) > 20.f && s.card()->bar.at(s.now + BAR / 2) < 50.f);
        CHECK(s.card()->bar.at(s.now + BAR) == 60.f);
        s.run(SECOND);
        s.write(A, json("Игра", "второй шаг", 0));
        s.scan();
        CHECK(s.card()->bar.at(s.now) == 0.f);
    }
    {
        scene = "следующая игра в том же файле";
        Console s;
        s.scan();
        s.board.setOnScreen(true, s.now);
        s.write(A, json("Первая", "", 90));
        s.scan();
        s.run(10 * SECOND);
        s.board.cards()[0].iconTried = true;            // значок первой игры прочитан
        s.write(A, json("Первая", "", 100)); s.scan();
        CHECK(s.card()->iconTried);
        s.write(A, json("Вторая", "", 0)); s.scan();
        CHECK(!s.card()->iconTried && s.card()->bar.at(s.now) == 0.f);
        s.run(SECOND);
        CHECK(s.board.cards().size() == 1 && s.card()->content.title == "Вторая");
        CHECK(s.sounds == 1 && s.card()->height(s.now) == SLIM_H);   // без нового звука, так и осталась строкой
    }
    {
        scene = "о работе уже сообщали";
        Console s;
        s.scan();
        s.board.setOnScreen(true, s.now);
        s.write(A, json("Игра", "", 10, ",\"quiet\":true"));
        s.scan();
        s.run(MS);
        CHECK(s.card()->open.at(s.now) == 0.f);
        s.run(SECOND);
        CHECK(s.sounds == 0 && s.card()->height(s.now) == SLIM_H);
        CHECK(s.board.tap(5, s.now));                   // касание раскрывает, как обычную
        s.run(SECOND);
        CHECK(s.card()->height(s.now) == FULL_H);
        s.write(A, json("Игра", "", 20)); s.scan(); s.run(10 * SECOND);
        CHECK(s.sounds == 0 && s.card()->height(s.now) == SLIM_H);
    }
    {
        scene = "файл пропал на один проход";
        Console s;
        s.scan();
        s.board.setOnScreen(true, s.now);
        s.write(A, json("Игра", "", 10));
        s.scan(); s.run(SECOND);
        const auto keep = s.files;
        s.files.clear(); s.scan();
        CHECK(s.card() && s.card()->state == Card::State::Shown);
        s.files = keep; s.scan();
        CHECK(s.card()->state == Card::State::Shown && s.card()->missed == 0);
        s.write(A, "{\"title\":\"Иг"); s.scan();         // застали за записью
        CHECK(s.card()->content.title == "Игра" && s.card()->state == Card::State::Shown);
        s.files.clear(); s.scan(); s.scan();
        CHECK(s.card()->state == Card::State::Leaving && s.board.shown());
        s.run(SECOND);
        CHECK(!s.card());
    }
    {
        scene = "старый файл от упавшей программы";
        Console s;
        s.write(A, json("Игра", "", 40));
        s.now += 300 * SECOND;
        s.scan();
        s.board.setOnScreen(true, s.now);
        s.run(10 * SECOND);
        CHECK(s.card() && !s.board.shown() && s.frames == 0);
        s.run(25 * SECOND);
        CHECK(!s.card() && s.files.empty() && s.removed == std::vector<std::string>{A});
    }
    {
        scene = "старый файл, а программа снова пишет";
        Console s;
        s.write(A, json("Игра", "", 40));
        s.now += 300 * SECOND;
        s.scan();
        s.board.setOnScreen(true, s.now);
        s.run(2 * SECOND);
        s.write(A, json("Игра", "", 40));               // то же самое, но запись свежая
        s.run(2 * SECOND);
        CHECK(s.board.shown() && s.sounds == 0);
    }
    {
        scene = "ничего не меняется, но файл переписывают";
        Console s;
        s.scan();
        s.board.setOnScreen(true, s.now);
        for (int i = 0; i < 12; ++i) { s.write(A, json("Игра", "Нет сети", 40)); s.run(10 * SECOND); }
        CHECK(s.board.shown() && s.removed.empty());
        s.run(45 * SECOND);                             // программа упала
        CHECK(!s.board.shown() && !s.card() && s.files.empty());
    }
    {
        scene = "касания";
        Console s;
        s.scan();
        s.board.setOnScreen(true, s.now);
        s.write(A, json("Игра", "", 10));
        s.write(B, json("Вторая", "", -1));
        s.scan(); s.run(SECOND);
        CHECK(s.card(0)->height(s.now) == FULL_H && s.card(1)->height(s.now) == FULL_H);
        CHECK(!s.board.tap(2 * FULL_H + 1, s.now));
        s.run(9 * SECOND);
        s.write(A, json("Игра", "", 20)); s.write(B, json("Вторая", "", -1)); s.scan();
        CHECK(s.card(0)->height(s.now) == SLIM_H && s.card(1)->height(s.now) == SLIM_H);
        CHECK(s.board.tap(SLIM_H + 5, s.now));          // вторая — раскрылась
        s.run(SECOND);
        CHECK(s.card(0)->height(s.now) == SLIM_H && s.card(1)->height(s.now) == FULL_H);
        CHECK(s.board.tap(SLIM_H + 5, s.now));          // ещё раз — убрана
        s.run(2 * SECOND);
        CHECK(s.marks.count(B) == 1 && s.marks.count(A) == 0);
        CHECK(s.board.offset(s.now) == SLIM_H && s.board.cards().size() == 1);
        s.write(B, json("Вторая", "", 50)); s.write(A, json("Игра", "", 30)); s.run(3 * SECOND);
        CHECK(s.board.cards().size() == 1 && s.card()->file == A);
        Console next;                                   // следующий оверлей: файлы и отметки те же
        next.now = s.now; next.files = s.files; next.marks = s.marks;
        next.scan();
        next.board.setOnScreen(true, next.now);
        CHECK(!next.board.shown());                     // жива ли программа, видно по следующей записи
        next.write(A, json("Игра", "", 31)); next.scan();
        next.run(MS);
        CHECK(next.board.shown() && next.card()->open.at(next.now) == 0.f);
        next.run(2 * SECOND);
        CHECK(next.board.cards().size() == 1 && next.card()->file == A);
        CHECK(next.card()->height(next.now) == SLIM_H && next.sounds == 0);   // продолжилась строкой и молча
        next.erase(B); next.scan();
        CHECK(next.marks.empty());
    }
    {
        scene = "открыли окно";
        Console s;
        s.scan();
        s.write(A, json("Игра", "", 10));               // появилась, пока окно открыто
        s.scan();
        s.run(10 * SECOND);
        CHECK(s.board.shown() && s.frames == 0 && s.board.offset(s.now) == 0.f && !s.board.tap(5, s.now));
        s.write(A, json("Игра", "", 20));
        s.board.setOnScreen(true, s.now);
        s.run(SECOND);
        CHECK(s.sounds == 0 && s.card()->height(s.now) == FULL_H);
        s.board.setOnScreen(false, s.now);
        CHECK(s.board.offset(s.now) == 0.f);
        s.erase(A);
        s.run(2 * SECOND);
        CHECK(!s.card());
    }
    {
        scene = "не больше трёх, выключенный вид";
        Console s;
        s.scan();
        bool kinds[4] = { true, true, true, true };
        s.board.kinds = kinds;
        s.board.setOnScreen(true, s.now);
        for (int i = 0; i < 5; ++i) s.write("X-" + std::to_string(i) + ".progress", json("Файл", "", i));
        s.scan();
        CHECK(s.board.cards().size() == MAX_CARDS);
        s.run(SECOND);
        kinds[0] = false;
        s.scan(); s.run(SECOND);
        CHECK(!s.board.shown());
        const int frames = s.frames;
        for (int i = 0; i < 5; ++i) { s.write("X-1.progress", json("Файл", "", 50 + i)); s.run(SECOND); }
        CHECK(!s.board.shown() && s.frames == frames);
        s.board.clear();
        CHECK(!s.card());
    }
    {
        scene = "сколько спит главный поток";
        Console s;
        s.scan();
        s.board.setOnScreen(true, s.now);
        s.write(A, json("Игра", "", 10));
        s.scan();
        CHECK(s.board.wait(s.now) == 0);
        s.run(SECOND);
        CHECK(s.board.wait(s.now) == SECOND);
        s.run(6500 * MS);
        CHECK(s.board.wait(s.now) > 0 && s.board.wait(s.now) < SECOND);   // скоро сожмётся
        s.write(A, json("Игра", "", -1)); s.scan(); s.run(100 * MS);
        CHECK(s.board.wait(s.now) == 40 * MS);
    }
    std::printf(failed ? "%d of %d checks failed\n" : "progress card: %d checks passed\n", failed ? failed : checks, checks);
    return failed != 0;
}
