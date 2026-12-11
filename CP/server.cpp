#include "common.h"

#include <sys/file.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

struct Game {
    std::string players[2];
    Board boards[2];
    bool placed[2] = {false, false};
    bool present[2] = {false, false};
    int turn = 0;
    bool over = false;
    int winner = -1;
    int event_id = 0;
    std::string last_event;
    bool started() const { return !players[1].empty() && placed[0] && placed[1]; }
};

struct Session {
    std::string login;
    pid_t pid;
    Channel* ch;
    std::string game;
    int idx = -1;
};

static std::mutex g_mtx;
static std::condition_variable g_cv;
static std::map<std::string, Game> g_games;
static std::map<std::string, std::pair<int, int>> g_stats;
static std::set<std::string> g_online;
static std::vector<std::thread> g_threads;
static volatile sig_atomic_t g_stop = 0;
static const char* STATS_FILE = "stats.txt";

static void log_msg(const std::string& s) {
    std::time_t t = std::time(nullptr);
    char buf[16];
    std::strftime(buf, sizeof buf, "%H:%M:%S", std::localtime(&t));
    std::cout << "[" << buf << "] " << s << std::endl;
}

static void load_stats() {
    std::ifstream in(STATS_FILE);
    std::string login;
    int w, l;
    while (in >> login >> w >> l) g_stats[login] = {w, l};
}

static void save_stats() {
    std::ofstream out(STATS_FILE);
    if (!out) { perror("save_stats"); return; }
    for (auto& [login, wl] : g_stats) out << login << ' ' << wl.first << ' ' << wl.second << '\n';
}

static void push_event(Game& g, const std::string& text) {
    g.last_event = text;
    g.event_id++;
    g_cv.notify_all();
}

static void finish_game(Game& g, int winner, const std::string& reason) {
    g.over = true;
    g.winner = winner;
    g_stats[g.players[winner]].first++;
    g_stats[g.players[1 - winner]].second++;
    save_stats();
    log_msg("Игра окончена: победил " + g.players[winner] + " (" + reason + ")");
    push_event(g, reason + " Победитель: " + g.players[winner] + ".");
}

static void fill_view(Message& r, const Game& g, int me) {
    r.own = g.boards[me];
    if (!g.players[1 - me].empty()) {
        r.enemy = g.boards[1 - me];
        for (auto& row : r.enemy.c)
            for (char& c : row)
                if (c == SHIP) c = EMPTY;
    } else {
        board_clear(r.enemy);
    }
    r.started = g.started();
    r.game_over = g.over;
    r.you_won = g.over && g.winner == me;
    r.your_turn = g.started() && !g.over && g.turn == me;
    r.event_id = g.event_id;
    copy_str(r.text, g.last_event, TEXT_LEN);
}

static int apply_hit(Board& b, int x, int y) {
    std::vector<std::pair<int, int>> cells, st{{x, y}};
    bool seen[N][N] = {};
    seen[y][x] = true;
    bool alive = false;
    while (!st.empty()) {
        auto [cx, cy] = st.back();
        st.pop_back();
        cells.push_back({cx, cy});
        const int d[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        for (auto& v : d) {
            int nx = cx + v[0], ny = cy + v[1];
            if (!in_range(nx, ny) || seen[ny][nx]) continue;
            if (b.c[ny][nx] == SHIP || b.c[ny][nx] == HIT) {
                seen[ny][nx] = true;
                if (b.c[ny][nx] == SHIP) alive = true;
                st.push_back({nx, ny});
            }
        }
    }
    if (alive) return SHOT_HIT;
    for (auto [cx, cy] : cells) b.c[cy][cx] = KILLED;
    for (auto [cx, cy] : cells)
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++)
                if (in_range(cx + dx, cy + dy) && b.c[cy + dy][cx + dx] == EMPTY)
                    b.c[cy + dy][cx + dx] = MISS;
    return SHOT_KILL;
}

static bool has_ships(const Board& b) {
    for (auto& row : b.c)
        for (char c : row)
            if (c == SHIP) return true;
    return false;
}

static bool valid_fleet(const Board& b) {
    int cnt[N + 1] = {};
    bool seen[N][N] = {};
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            char c = b.c[y][x];
            if (c != EMPTY && c != SHIP) return false;
            if (c != SHIP) continue;
            for (int dy = -1; dy <= 1; dy += 2)
                for (int dx = -1; dx <= 1; dx += 2)
                    if (in_range(x + dx, y + dy) && b.c[y + dy][x + dx] == SHIP) return false;
            if (seen[y][x]) continue;
            bool horiz = x + 1 < N && b.c[y][x + 1] == SHIP;
            int len = 0;
            for (int cx = x, cy = y; in_range(cx, cy) && b.c[cy][cx] == SHIP; horiz ? cx++ : cy++) {
                seen[cy][cx] = true;
                len++;
            }
            if (len > 4) return false;
            cnt[len]++;
        }
    int need[N + 1] = {};
    for (int len : FLEET) need[len]++;
    return std::equal(cnt, cnt + N + 1, need);
}

static void detach_locked(Session& s) {
    if (s.game.empty()) return;
    auto it = g_games.find(s.game);
    if (it != g_games.end()) {
        Game& g = it->second;
        int me = s.idx;
        if (!g.over && !g_stop) {
            if (g.players[1].empty()) {
                g_games.erase(it);
                log_msg("Игра «" + s.game + "» удалена (создатель вышел)");
                s.game.clear();
                return;
            }
            finish_game(g, 1 - me, "Игрок " + s.login + " покинул игру.");
        }
        g.present[me] = false;
        if (!g.present[0] && !g.present[1]) {
            g_games.erase(it);
            log_msg("Игра «" + s.game + "» закрыта");
        }
    }
    s.game.clear();
    s.idx = -1;
}

static void error(Message& r, const std::string& text) {
    r.status = ST_ERROR;
    copy_str(r.text, text, TEXT_LEN);
}

static void handle(Session& s, const Message& q, Message& r) {
    std::memset(&r, 0, sizeof r);
    r.cmd = q.cmd;
    r.status = ST_OK;
    std::unique_lock<std::mutex> lk(g_mtx);

    std::string game_name(q.game, strnlen(q.game, NAME_LEN));
    Game* g = nullptr;
    if (!s.game.empty()) {
        auto it = g_games.find(s.game);
        if (it != g_games.end()) g = &it->second;
    }
    bool needs_game = q.cmd == CMD_PLACE || q.cmd == CMD_WAIT || q.cmd == CMD_SHOT;
    if (needs_game && !g) return error(r, "Вы не находитесь в игре");

    switch (q.cmd) {
    case CMD_LIST: {
        std::ostringstream os;
        int n = 0;
        for (auto& [name, gm] : g_games) {
            if (gm.over) continue;
            bool full = !gm.players[1].empty();
            os << "  " << name << "  (создатель: " << gm.players[0] << ", "
               << (full ? "идёт игра: " + gm.players[0] + " vs " + gm.players[1] : "ждёт соперника")
               << ")\n";
            n++;
        }
        std::string text = n ? "Открытые игры:\n" + os.str() : "Сейчас нет открытых игр.\n";
        copy_str(r.text, text, TEXT_LEN);
        break;
    }
    case CMD_CREATE: {
        if (g) return error(r, "Вы уже в игре");
        game_name = trim(game_name);
        if (game_name.empty()) return error(r, "Имя игры не может быть пустым");
        if (g_games.count(game_name)) return error(r, "Игра с таким именем уже существует");
        Game& ng = g_games[game_name];
        ng.players[0] = s.login;
        ng.present[0] = true;
        board_clear(ng.boards[0]);
        board_clear(ng.boards[1]);
        s.game = game_name;
        s.idx = 0;
        push_event(ng, "Игра «" + game_name + "» создана. Ожидание соперника...");
        log_msg(s.login + " создал игру «" + game_name + "»");
        fill_view(r, ng, 0);
        break;
    }
    case CMD_JOIN: {
        if (g) return error(r, "Вы уже в игре");
        auto it = g_games.find(trim(game_name));
        if (it == g_games.end()) return error(r, "Игра не найдена");
        Game& jg = it->second;
        if (jg.over) return error(r, "Эта игра уже завершена");
        if (!jg.players[1].empty()) return error(r, "В игре уже два игрока");
        if (jg.players[0] == s.login) return error(r, "Нельзя играть с самим собой");
        jg.players[1] = s.login;
        jg.present[1] = true;
        s.game = it->first;
        s.idx = 1;
        push_event(jg, s.login + " присоединился к игре. Расставьте корабли.");
        log_msg(s.login + " присоединился к игре «" + s.game + "»");
        fill_view(r, jg, 1);
        break;
    }
    case CMD_STATS: {
        auto it = g_stats.find(s.login);
        r.wins = it == g_stats.end() ? 0 : it->second.first;
        r.losses = it == g_stats.end() ? 0 : it->second.second;
        break;
    }
    case CMD_PLACE: {
        if (g->placed[s.idx]) return error(r, "Корабли уже расставлены");
        if (!valid_fleet(q.own)) return error(r, "Некорректная расстановка кораблей");
        g->boards[s.idx] = q.own;
        g->placed[s.idx] = true;
        if (g->started()) {
            g->turn = 0;
            push_event(*g, "Оба игрока готовы! Первым ходит " + g->players[0] + ".");
        } else {
            push_event(*g, s.login + " расставил корабли.");
        }
        fill_view(r, *g, s.idx);
        break;
    }
    case CMD_WAIT: {

        int me = s.idx;
        g_cv.wait_for(lk, std::chrono::seconds(1), [&] {
            return g_stop || g->over || g->event_id != q.event_id ||
                   (g->started() && g->turn == me);
        });
        fill_view(r, *g, me);
        break;
    }
    case CMD_SHOT: {
        int me = s.idx;
        if (!g->started()) return error(r, "Игра ещё не началась");
        if (g->over) return error(r, "Игра уже окончена");
        if (g->turn != me) return error(r, "Сейчас не ваш ход");
        if (!in_range(q.x, q.y)) return error(r, "Координаты вне поля");
        Board& target = g->boards[1 - me];
        char& cell = target.c[q.y][q.x];
        if (cell != EMPTY && cell != SHIP) return error(r, "Сюда уже стреляли");
        std::string where = s.login + " стреляет в " + coord_str(q.x, q.y) + ": ";
        if (cell == EMPTY) {
            cell = MISS;
            r.shot_result = SHOT_MISS;
            g->turn = 1 - me;
            push_event(*g, where + "мимо. Ход переходит к " + g->players[1 - me] + ".");
        } else {
            cell = HIT;
            r.shot_result = apply_hit(target, q.x, q.y);
            if (r.shot_result == SHOT_KILL && !has_ships(target)) {
                push_event(*g, where + "убит!");
                finish_game(*g, me, "Все корабли " + g->players[1 - me] + " потоплены.");
            } else {
                push_event(*g, where + (r.shot_result == SHOT_KILL ? "убит!" : "ранен!") +
                                   " " + s.login + " стреляет ещё раз.");
            }
        }
        fill_view(r, *g, me);
        break;
    }
    case CMD_LEAVE:
    case CMD_QUIT:
        detach_locked(s);
        break;
    default:
        error(r, "Неизвестная команда");
    }
}

static void session_thread(Session s) {
    for (;;) {
        if (sem_wait_ms(&s.ch->req_ready, 1000) == -1) {
            if (g_stop) break;
            if (!process_alive(s.pid)) {
                log_msg(s.login + " отключился аварийно");
                break;
            }
            continue;
        }
        Message q = s.ch->req;
        Message r;
        handle(s, q, r);
        s.ch->resp = r;
        sem_post(&s.ch->resp_ready);
        if (q.cmd == CMD_QUIT) {
            log_msg(s.login + " отключился");
            break;
        }
        if (g_stop) break;
    }
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        detach_locked(s);
    }
    sem_destroy(&s.ch->req_ready);
    sem_destroy(&s.ch->resp_ready);
    munmap(s.ch, sizeof(Channel));
    unlink(channel_path(s.login).c_str());
    std::lock_guard<std::mutex> lk(g_mtx);
    g_online.erase(s.login);
}

static void on_signal(int) { g_stop = 1; }

int main() {
    struct sigaction sa{};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    int lock_fd = open(LOBBY_PATH, O_RDWR | O_CREAT, 0666);
    if (lock_fd == -1) { perror("Не удалось открыть лобби"); return 1; }
    if (flock(lock_fd, LOCK_EX | LOCK_NB) == -1) {
        std::cerr << "Сервер уже запущен (лобби " << LOBBY_PATH << " занято другим сервером)." << std::endl;
        close(lock_fd);
        return 1;
    }
    if (ftruncate(lock_fd, sizeof(Lobby)) == -1) { perror("ftruncate"); return 1; }
    auto* lobby = (Lobby*)mmap(nullptr, sizeof(Lobby), PROT_READ | PROT_WRITE, MAP_SHARED, lock_fd, 0);
    if (lobby == MAP_FAILED) { perror("Не удалось отобразить лобби"); return 1; }

    load_stats();

    std::memset(lobby, 0, sizeof(Lobby));
    if (sem_init(&lobby->mutex, 1, 1) == -1 || sem_init(&lobby->request, 1, 0) == -1 ||
        sem_init(&lobby->response, 1, 0) == -1) {
        perror("sem_init");
        return 1;
    }
    lobby->server_pid = getpid();
    log_msg("Сервер запущен (pid " + std::to_string(getpid()) + "). Лобби: " + LOBBY_PATH);
    log_msg("Остановка: Ctrl+C");

    while (!g_stop) {
        if (sem_wait_ms(&lobby->request, 1000) == -1) continue;

        std::string login(lobby->login, strnlen(lobby->login, NAME_LEN));
        pid_t cpid = lobby->client_pid;
        lobby->status = ST_ERROR;

        bool busy;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            busy = g_online.count(login) > 0;
        }
        if (!valid_login(login)) {
            copy_str(lobby->text, "Логин: латинские буквы, цифры и _, до 31 символа", sizeof lobby->text);
        } else if (busy) {
            copy_str(lobby->text, "Игрок с таким логином уже в сети", sizeof lobby->text);
        } else {
            std::string path = channel_path(login);
            auto* ch = (Channel*)map_file(path.c_str(), sizeof(Channel), true);
            if (!ch || sem_init(&ch->req_ready, 1, 0) == -1 || sem_init(&ch->resp_ready, 1, 0) == -1) {
                perror("Создание канала клиента");
                copy_str(lobby->text, "Ошибка сервера при создании канала", sizeof lobby->text);
            } else {
                {
                    std::lock_guard<std::mutex> lk(g_mtx);
                    g_online.insert(login);
                }
                Session s{login, cpid, ch, "", -1};
                g_threads.emplace_back(session_thread, s);
                lobby->status = ST_OK;
                copy_str(lobby->text, "Добро пожаловать, " + login + "!", sizeof lobby->text);
                log_msg(login + " подключился (pid " + std::to_string(cpid) + ")");
            }
        }
        sem_post(&lobby->response);
    }

    log_msg("Остановка сервера...");
    g_cv.notify_all();
    for (auto& t : g_threads) t.join();
    save_stats();
    munmap(lobby, sizeof(Lobby));
    unlink(LOBBY_PATH);
    close(lock_fd);
    return 0;
}
