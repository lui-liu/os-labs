#include <dlfcn.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "contract.h"

static const char *LIBRARY_PATHS[] = {"./libimpl1.so", "./libimpl2.so"};

static void *library = NULL;
static int current = 0;
static cos_derivative_func *cos_derivative_impl;
static area_func *area_impl;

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

static float cos_derivative_stub(float a, float dx) {
    (void)a;
    (void)dx;
    print(STDERR_FILENO, "warning: cos_derivative is not available\n");
    return 0.0f;
}

static float area_stub(float a, float b) {
    (void)a;
    (void)b;
    print(STDERR_FILENO, "warning: area is not available\n");
    return 0.0f;
}

static int load_library(int index) {
    if (library != NULL) {
        dlclose(library);
    }
    current = index;
    cos_derivative_impl = cos_derivative_stub;
    area_impl = area_stub;

    library = dlopen(LIBRARY_PATHS[index], RTLD_LOCAL | RTLD_NOW);
    if (library == NULL) {
        print(STDERR_FILENO, "error: failed to load %s: %s\n", LIBRARY_PATHS[index], dlerror());
        return 0;
    }

    cos_derivative_func *cd = (cos_derivative_func *)dlsym(library, "cos_derivative");
    if (cd != NULL) {
        cos_derivative_impl = cd;
    } else {
        print(STDERR_FILENO, "warning: failed to find cos_derivative in %s\n", LIBRARY_PATHS[index]);
    }

    area_func *ar = (area_func *)dlsym(library, "area");
    if (ar != NULL) {
        area_impl = ar;
    } else {
        print(STDERR_FILENO, "warning: failed to find area in %s\n", LIBRARY_PATHS[index]);
    }
    return 1;
}

int main(void) {
    load_library(0);
    print(STDOUT_FILENO,
          "Program 2 (libraries loaded at run time), using %s\n"
          "Commands:\n"
          "  0           - switch implementation\n"
          "  1 <a> <dx>  - derivative of cos(x) at point a with step dx\n"
          "  2 <a> <b>   - area of a figure with sides a and b\n"
          "  Ctrl+D      - exit\n",
          LIBRARY_PATHS[current]);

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
            if (load_library(1 - current)) {
                print(STDOUT_FILENO, "switched to implementation #%d (%s)\n",
                      current + 1, LIBRARY_PATHS[current]);
            }
        } else if (strcmp(tokens[0], "1") == 0) {
            float a, dx;
            if (count != 3 || !parse_float(tokens[1], &a) || !parse_float(tokens[2], &dx)) {
                print(STDERR_FILENO, "error: usage: 1 <a> <dx>, a and dx are numbers\n");
            } else if (dx == 0.0f) {
                print(STDERR_FILENO, "error: dx must not be zero\n");
            } else {
                print(STDOUT_FILENO, "cos'(%g) with dx=%g = %.8f  (exact -sin(a) = %.8f)\n",
                      a, dx, cos_derivative_impl(a, dx), -sin(a));
            }
        } else if (strcmp(tokens[0], "2") == 0) {
            float a, b;
            if (count != 3 || !parse_float(tokens[1], &a) || !parse_float(tokens[2], &b)) {
                print(STDERR_FILENO, "error: usage: 2 <a> <b>, a and b are numbers\n");
            } else if (a <= 0.0f || b <= 0.0f) {
                print(STDERR_FILENO, "error: sides must be positive\n");
            } else {
                print(STDOUT_FILENO, "area(%g, %g) = %g\n", a, b, area_impl(a, b));
            }
        } else {
            print(STDERR_FILENO, "error: unknown command '%s'\n", tokens[0]);
        }
    }

    if (library != NULL) {
        dlclose(library);
    }
    if (r < 0) {
        print(STDERR_FILENO, "error: failed to read input\n");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
