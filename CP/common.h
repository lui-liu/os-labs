#pragma once

#include <fcntl.h>
#include <semaphore.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <random>
#include <string>

constexpr const char* LOBBY_PATH = "/tmp/seabattle_lobby.mmap";
inline std::string channel_path(const std::string& login) {
    return "/tmp/seabattle_client_" + login + ".mmap";
}

constexpr int N = 10;
constexpr int NAME_LEN = 32;
constexpr int TEXT_LEN = 2048;
constexpr int FLEET[] = {4, 3, 3, 2, 2, 2, 1, 1, 1, 1};
constexpr int FLEET_SIZE = sizeof(FLEET) / sizeof(FLEET[0]);

constexpr char EMPTY = '.';
constexpr char SHIP = 'O';
constexpr char HIT = 'X';
constexpr char MISS = '*';
constexpr char KILLED = '#';

enum Cmd {
    CMD_LIST = 1,
    CMD_CREATE,
    CMD_JOIN,
    CMD_STATS,
    CMD_PLACE,
    CMD_WAIT,
    CMD_SHOT,
    CMD_LEAVE,
    CMD_QUIT
};

enum Status { ST_OK = 0, ST_ERROR = 1 };
enum ShotResult { SHOT_MISS = 0, SHOT_HIT = 1, SHOT_KILL = 2 };

struct Board {
    char c[N][N];
};

struct Message {
    int cmd;
    int status;
    char game[NAME_LEN];
    int x, y;
    int shot_result;
    int event_id;
    int your_turn, started, game_over, you_won;
    int wins, losses;
    Board own;
    Board enemy;
    char text[TEXT_LEN];
};

struct Lobby {
    pid_t server_pid;
    sem_t mutex;
    sem_t request;
    sem_t response;
    char login[NAME_LEN];
    pid_t client_pid;
    int status;
    char text[256];
};

struct Channel {
    sem_t req_ready;
    sem_t resp_ready;
    Message req;
    Message resp;
};

inline void* map_file(const char* path, size_t size, bool create) {
    int fd = create ? open(path, O_RDWR | O_CREAT | O_TRUNC, 0666) : open(path, O_RDWR);
    if (fd == -1) return nullptr;
    if (create) {
        if (ftruncate(fd, (off_t)size) == -1) {
            int e = errno; close(fd); errno = e;
            return nullptr;
        }
    } else {
        struct stat st;
        if (fstat(fd, &st) == -1 || (size_t)st.st_size < size) {
            close(fd); errno = EINVAL;
            return nullptr;
        }
    }
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    int e = errno;
    close(fd);
    errno = e;
    return p == MAP_FAILED ? nullptr : p;
}

inline int sem_wait_ms(sem_t* s, int ms) {
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    while (sem_timedwait(s, &ts) == -1) {
        if (errno == EINTR) continue;
        return -1;
    }
    return 0;
}

inline bool process_alive(pid_t pid) {
    if (pid <= 0) return false;
    return kill(pid, 0) == 0 || errno == EPERM;
}

inline void copy_str(char* dst, const std::string& src, size_t cap) {
    std::strncpy(dst, src.c_str(), cap - 1);
    dst[cap - 1] = '\0';
}

inline std::string trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

inline bool valid_login(const std::string& s) {
    if (s.empty() || s.size() >= NAME_LEN) return false;
    for (unsigned char ch : s)
        if (!std::isalnum(ch) && ch != '_') return false;
    return true;
}

inline void board_clear(Board& b) { std::memset(b.c, EMPTY, sizeof b.c); }
inline bool in_range(int x, int y) { return x >= 0 && x < N && y >= 0 && y < N; }

inline bool can_place(const Board& b, int x, int y, int len, bool horiz) {
    for (int i = 0; i < len; i++) {
        int cx = x + (horiz ? i : 0), cy = y + (horiz ? 0 : i);
        if (!in_range(cx, cy)) return false;
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++) {
                int nx = cx + dx, ny = cy + dy;
                if (in_range(nx, ny) && b.c[ny][nx] == SHIP) return false;
            }
    }
    return true;
}

inline void place_ship(Board& b, int x, int y, int len, bool horiz) {
    for (int i = 0; i < len; i++) b.c[y + (horiz ? 0 : i)][x + (horiz ? i : 0)] = SHIP;
}

inline Board random_board(std::mt19937& rng) {
    for (;;) {
        Board b;
        board_clear(b);
        bool ok = true;
        for (int k = 0; k < FLEET_SIZE && ok; k++) {
            ok = false;
            for (int t = 0; t < 1000; t++) {
                bool h = rng() % 2;
                int x = rng() % N, y = rng() % N;
                if (can_place(b, x, y, FLEET[k], h)) {
                    place_ship(b, x, y, FLEET[k], h);
                    ok = true;
                    break;
                }
            }
        }
        if (ok) return b;
    }
}

inline bool parse_coord(const std::string& raw, int& x, int& y) {
    std::string s = trim(raw);
    if (s.size() < 2 || s.size() > 3) return false;
    char c = (char)std::toupper((unsigned char)s[0]);
    if (c < 'A' || c >= 'A' + N) return false;
    for (size_t i = 1; i < s.size(); i++)
        if (!std::isdigit((unsigned char)s[i])) return false;
    int num = std::stoi(s.substr(1));
    if (num < 1 || num > N) return false;
    x = c - 'A';
    y = num - 1;
    return true;
}

inline std::string coord_str(int x, int y) {
    return std::string(1, (char)('A' + x)) + std::to_string(y + 1);
}
