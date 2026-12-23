#include "../libtesla/include/notification_kind.hpp"
#include <cstdio>

using tsl::NotificationKind;

int main() {
    struct { NotificationKind want; const char *title, *text; } const tests[] = {
        {NotificationKind::Error,   "", "Ryazha-clk\nSecmon read failed! Exosphere is too old"},
        {NotificationKind::Error,   "", "Kip/sysmodule mismatch!\nPlease reinstall Ryazha-clk"},
        {NotificationKind::Success, "", "Ryazha-clk has been installed"},
        {NotificationKind::Success, "", "Kip settings restored\nPlease reboot"},
        {NotificationKind::Error,   "", "Консоль зависла: последняя правка откачена"},
        {NotificationKind::Error,   "", "Overlay does not exist!"},
        {NotificationKind::Warning, "", "Incompatible on AMS v1.10+"},
        {NotificationKind::Warning, "", "Not enough memory."},
        {NotificationKind::Warning, "", "Forcing support can be dangerous."},
        {NotificationKind::Success, "", "Task is complete!"},
        {NotificationKind::Error,   "", "Task has failed."},
        {NotificationKind::Info,    "", "New update is available!"},
        {NotificationKind::Info,    "", "Доступны обновления"},
        {NotificationKind::Info,    "", "Доступно обновление Sys-clk"},
        {NotificationKind::Success, "", "Обновлено 3 оверлея"},
        {NotificationKind::Success, "", "Sys-clk обновлён до 3.7.2"},
        {NotificationKind::Info,    "", "Восстановление настроек…"},
        {NotificationKind::Success, "", "Настройки восстановлены"},
        {NotificationKind::Success, "", "Готово"},
        {NotificationKind::Info,    "", "Готовится резервная копия"},
        {NotificationKind::Error,   "", "Файл не найден"},
        {NotificationKind::Error,   "", "Настройки не сохранены"},
        {NotificationKind::Error,   "", "Update was not installed"},
        {NotificationKind::Success, "", "Scan finished: 0 errors"},
        {NotificationKind::Success, "", "Проверка завершена без ошибок"},
        {NotificationKind::Error,   "", "Scan finished with 2 errors"},
        {NotificationKind::Error,   "", "10 errors"},
        {NotificationKind::Info,    "", "Частота зависит от профиля"},
        {NotificationKind::Error,   "", "Гра завис"},
        {NotificationKind::Info,    "", "Оновлення доступне"},
        {NotificationKind::Success, "", "Оновлено"},
        {NotificationKind::Error,   "", "Помилка запису"},
        {NotificationKind::Warning, "", "Увага: мало заряду"},
        {NotificationKind::Warning, "Внимание", "Консоль перейдёт в режим сна"},
        {NotificationKind::Error,   "Ошибка", "Перезагрузите консоль"},
        {NotificationKind::Warning, "", "Низкий заряд, батарея разряжается"},
        {NotificationKind::Info,    "", "Ryzhand has started."},
        {NotificationKind::Info,    "", "Startup folder set"},
        {NotificationKind::Error,   "", "Failed to switch folder"},
        {NotificationKind::Info,    "", "Scan stopped"},
        {NotificationKind::Info,    "", "Режим изменён: док"},
        {NotificationKind::Info,    "", "Профиль «Экономия» включён"},
        {NotificationKind::Error,   "", "CANNOT OPEN FILE"},
        {NotificationKind::Error,   "", "ОШИБКА ДИСКА"},
        {NotificationKind::Info,    "", "Already playing"},
        {NotificationKind::Success, "", "Тема применена"},
        {NotificationKind::Info,    "", "Загрузка…"},
        {NotificationKind::Success, "", "Archive downloaded"},
        {NotificationKind::Info,    "", "Время удаления: 5 минут"},
        {NotificationKind::Info,    "", "Завершение работы через 5 с"},
        {NotificationKind::Success, "", "Работа завершена"},
        {NotificationKind::Info,    "", "Удаление файла"},
        {NotificationKind::Success, "", "Файл удалён"},
        {NotificationKind::Success, "", "Відновлено"},
        {NotificationKind::Info,    "", "Відновлення"},
    };
    static const char* const names[] = {"info", "success", "warning", "error", "auto", "always"};
    int bad = 0;
    for (const auto& t : tests) {
        const NotificationKind got = tsl::detectNotificationKind(t.title, t.text);
        if (got == t.want) continue;
        ++bad;
        std::printf("%s instead of %s: %s | %s\n", names[static_cast<int>(got)], names[static_cast<int>(t.want)], t.title, t.text);
    }
    for (int i = 0; i < 4; ++i) bad += tsl::notificationKindFromName(names[i]) != static_cast<NotificationKind>(i);
    for (const char* other : {"", "auto", "always", "Error"}) bad += tsl::notificationKindFromName(other) != NotificationKind::Auto;
    return bad != 0;
}
