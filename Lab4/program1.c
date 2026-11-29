#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "contract.h"

static void print(int fd, const char *fmt, ...) {
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    int length = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (length >= (int)sizeof(buf)) {
        length = sizeof(buf) - 1;
    }
    if (length > 0) {
        write(fd, buf, length);
    }
}

static int read_line(char *buf, size_t size) {
    size_t n = 0;
    char c;
    ssize_t r;
    while ((r = read(STDIN_FILENO, &c, 1)) == 1 && c != '\n') {
        if (n + 1 < size) {
            buf[n++] = c;
        }
    }
    buf[n] = '\0';
    if (r < 0) {
        return -1;
    }
    return (r == 0 && n == 0) ? 0 : 1;
}

static int parse_float(const char *s, float *out) {
    char *end;
    *out = strtof(s, &end);
    return end != s && *end == '\0';
}

int main(void) {
    print(STDOUT_FILENO,
          "Program 1 (library linked at link time: libimpl1.so)\n"
          "Commands:\n"
          "  1 <a> <dx>  - derivative of cos(x) at point a with step dx\n"
          "  2 <a> <b>   - area of a figure with sides a and b\n"
          "  Ctrl+D      - exit\n");

    char line[1024];
    int r;
    while ((r = read_line(line, sizeof(line))) == 1) {
        char *tokens[3];
        int count = 0;
        for (char *tok = strtok(line, " \t"); tok != NULL; tok = strtok(NULL, " \t")) {
            if (count < 3) {
                tokens[count] = tok;
            }
            ++count;
        }
        if (count == 0) {
            continue;
        }

        if (strcmp(tokens[0], "0") == 0) {
            print(STDERR_FILENO, "warning: program 1 is linked with libimpl1.so, switching is not supported\n");
        } else if (strcmp(tokens[0], "1") == 0) {
            float a, dx;
            if (count != 3 || !parse_float(tokens[1], &a) || !parse_float(tokens[2], &dx)) {
                print(STDERR_FILENO, "error: usage: 1 <a> <dx>, a and dx are numbers\n");
            } else if (dx == 0.0f) {
                print(STDERR_FILENO, "error: dx must not be zero\n");
            } else {
                print(STDOUT_FILENO, "cos'(%g) with dx=%g = %.8f  (exact -sin(a) = %.8f)\n",
                      a, dx, cos_derivative(a, dx), -sin(a));
            }
        } else if (strcmp(tokens[0], "2") == 0) {
            float a, b;
            if (count != 3 || !parse_float(tokens[1], &a) || !parse_float(tokens[2], &b)) {
                print(STDERR_FILENO, "error: usage: 2 <a> <b>, a and b are numbers\n");
            } else if (a <= 0.0f || b <= 0.0f) {
                print(STDERR_FILENO, "error: sides must be positive\n");
            } else {
                print(STDOUT_FILENO, "area(%g, %g) = %g\n", a, b, area(a, b));
            }
        } else {
            print(STDERR_FILENO, "error: unknown command '%s'\n", tokens[0]);
        }
    }

    if (r < 0) {
        print(STDERR_FILENO, "error: failed to read input\n");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
