#include "common.h"

#include <iostream>

static Lobby* g_lobby = nullptr;
static Channel* g_ch = nullptr;
static pid_t g_server_pid = 0;
static std::string g_login;
static std::mt19937 g_rng(std::random_device{}() ^ (unsigned)getpid());

static void die(const std::string& msg) {
    std::cout << "\n" << msg << std::endl;
    if (g_ch) munmap(g_ch, sizeof(Channel));
    if (g_lobby) munmap(g_lobby, sizeof(Lobby));
    exit(1);
}

static Message call(Message q) {
    g_ch->req = q;
    sem_post(&g_ch->req_ready);
    while (sem_wait_ms(&g_ch->resp_ready, 1000) == -1)
        if (!process_alive(g_server_pid)) die("Сервер перестал отвечать.");
    return g_ch->resp;
}

static Message simple(int cmd, const std::string& game = "") {
    Message q{};
    q.cmd = cmd;
    copy_str(q.game, game, NAME_LEN);
    return call(q);
}

static void quit_and_exit() {
    simple(CMD_QUIT);
    munmap(g_ch, sizeof(Channel));
    munmap(g_lobby, sizeof(Lobby));
    std::cout << "\nДо встречи!" << std::endl;
    exit(0);
}

static std::string ask(const std::string& prompt) {
    std::cout << prompt << std::flush;
    std::string s;
    if (!std::getline(std::cin, s)) quit_and_exit();
    return trim(s);
}

static void draw_one(const Board& b) {
    std::cout << "\n    A B C D E F G H I J\n";
    for (int y = 0; y < N; y++) {
        char num[8];
        snprintf(num, sizeof num, "%3d ", y + 1);
        std::cout << num;
        for (int x = 0; x < N; x++) std::cout << b.c[y][x] << ' ';
        std::cout << '\n';
    }
}

static void draw_two(const Message& r) {
    std::cout << "\n     Ваше поле                     Поле соперника\n";
    std::cout << "    A B C D E F G H I J           A B C D E F G H I J\n";
    for (int y = 0; y < N; y++) {
        char num[8];
        snprintf(num, sizeof num, "%3d ", y + 1);
        std::cout << num;
        for (int x = 0; x < N; x++) std::cout << r.own.c[y][x] << ' ';
        std::cout << "      " << num;
        for (int x = 0; x < N; x++) std::cout << r.enemy.c[y][x] << ' ';
        std::cout << '\n';
    }
    std::cout << "  O — корабль, X — ранен, # — убит, * — мимо\n";
}

static void play_game() {

    Message place{};
    place.cmd = CMD_PLACE;
    place.own = random_board(g_rng);
    Message pr = call(place);
    if (pr.status != ST_OK) {
        std::cout << pr.text << "\n";
        return;
    }
    std::cout << "Ваши корабли расставлены:";
    draw_one(place.own);

    int last_event = -1;
    bool waiting_shown = false;
    for (;;) {
        Message q{};
        q.cmd = CMD_WAIT;
        q.event_id = last_event;
        Message r = call(q);
        if (r.status != ST_OK) {
            std::cout << r.text << "\n";
            return;
        }
        if (r.event_id != last_event) {
            last_event = r.event_id;
            if (r.started) draw_two(r);
            std::cout << ">> " << r.text << "\n";
            waiting_shown = false;
        }
        if (r.game_over) {
            std::cout << (r.you_won ? "\n*** ПОБЕДА! ***\n" : "\n*** Поражение. ***\n");
            simple(CMD_LEAVE);
            return;
        }
        if (!r.your_turn) {
            if (!waiting_shown) {
                std::cout << (r.started ? "Ход соперника, ждём...\n" : "Ждём соперника...\n");
                waiting_shown = true;
            }
            continue;
        }
        std::string s = ask("Ваш ход (например, B5; q — сдаться): ");
        if (s == "q") {
            simple(CMD_LEAVE);
            std::cout << "Вы сдались. Поражение засчитано.\n";
            return;
        }
        Message shot{};
        shot.cmd = CMD_SHOT;
        if (!parse_coord(s, shot.x, shot.y)) {
            std::cout << "Неверная клетка. Буква A-J и число 1-10, например E7.\n";
            continue;
        }
        Message res = call(shot);
        if (res.status != ST_OK) {
            std::cout << res.text << "\n";
            continue;
        }
        last_event = res.event_id;
        draw_two(res);
        std::cout << ">> " << res.text << "\n";
    }
}

static void connect_to_server() {
    g_lobby = (Lobby*)map_file(LOBBY_PATH, sizeof(Lobby), false);
    if (!g_lobby) die("Сервер не запущен (нет файла " + std::string(LOBBY_PATH) + ").");
    g_server_pid = g_lobby->server_pid;
    if (!process_alive(g_server_pid)) die("Сервер не запущен (файл лобби остался от старого запуска).");

    for (;;) {
        std::string login = ask("Введите логин: ");
        if (!valid_login(login)) {
            std::cout << "Логин: латинские буквы, цифры и _, до 31 символа.\n";
            continue;
        }

        while (sem_wait_ms(&g_lobby->mutex, 1000) == -1)
            if (!process_alive(g_server_pid)) die("Сервер перестал отвечать.");
        copy_str(g_lobby->login, login, NAME_LEN);
        g_lobby->client_pid = getpid();
        sem_post(&g_lobby->request);
        while (sem_wait_ms(&g_lobby->response, 1000) == -1)
            if (!process_alive(g_server_pid)) die("Сервер перестал отвечать.");
        int status = g_lobby->status;
        std::string text = g_lobby->text;
        sem_post(&g_lobby->mutex);

        std::cout << text << "\n";
        if (status != ST_OK) continue;
        g_ch = (Channel*)map_file(channel_path(login).c_str(), sizeof(Channel), false);
        if (!g_ch) die("Не удалось открыть канал: " + std::string(strerror(errno)));
        g_login = login;
        return;
    }
}

int main() {
    std::cout << "=== Морской бой ===\n";
    connect_to_server();

    for (;;) {
        std::cout << "\n--- Меню (" << g_login << ") ---\n"
                  << "1. Создать игру\n2. Присоединиться к игре\n3. Список игр\n"
                  << "4. Моя статистика\n0. Выход\n";
        std::string c = ask("> ");
        if (c == "1" || c == "2") {
            std::string name = ask("Имя игры: ");
            if (name.empty() || name.size() >= NAME_LEN) {
                std::cout << "Имя игры: от 1 до 31 символа.\n";
                continue;
            }
            Message r = simple(c == "1" ? CMD_CREATE : CMD_JOIN, name);
            std::cout << r.text << "\n";
            if (r.status == ST_OK) play_game();
        } else if (c == "3") {
            std::cout << simple(CMD_LIST).text;
        } else if (c == "4") {
            Message r = simple(CMD_STATS);
            std::cout << "Статистика " << g_login << ": побед — " << r.wins
                      << ", поражений — " << r.losses << "\n";
        } else if (c == "0") {
            quit_and_exit();
        } else if (!c.empty()) {
            std::cout << "Неизвестный пункт меню.\n";
        }
    }
}
