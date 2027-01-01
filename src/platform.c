#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#endif

#include "ward/platform.h"

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool ward_plat_win_append_arg(char *dst, size_t cap, size_t *len,
                              const char *arg) {
    if (dst == NULL || len == NULL || arg == NULL || cap == 0) {
        return false;
    }
    bool needs_quote = (arg[0] == '\0');
    for (const char *p = arg; *p != '\0'; p++) {
        if (*p == ' ' || *p == '\t' || *p == '"') {
            needs_quote = true;
            break;
        }
    }
    if (*len > 0) {
        if (*len + 1 >= cap) {
            return false;
        }
        dst[(*len)++] = ' ';
    }
    if (!needs_quote) {
        size_t alen = strlen(arg);
        if (*len + alen >= cap) {
            return false;
        }
        memcpy(dst + *len, arg, alen);
        *len += alen;
        dst[*len] = '\0';
        return true;
    }
    if (*len + 1 >= cap) {
        return false;
    }
    dst[(*len)++] = '"';
    for (const char *p = arg; *p != '\0';) {
        size_t bs = 0;
        while (*p == '\\') {
            bs++;
            p++;
        }
        if (*p == '\0') {
            /* Backslashes before closing quote must be doubled. */
            if (*len + bs * 2 >= cap) {
                return false;
            }
            for (size_t i = 0; i < bs * 2; i++) {
                dst[(*len)++] = '\\';
            }
            break;
        } else if (*p == '"') {
            /* Backslashes before '"' must be doubled, plus one to escape '"'. */
            if (*len + bs * 2 + 2 >= cap) {
                return false;
            }
            for (size_t i = 0; i < bs * 2 + 1; i++) {
                dst[(*len)++] = '\\';
            }
            dst[(*len)++] = '"';
            p++;
        } else {
            /* Literal backslashes not followed by '"' or end of arg. */
            if (*len + bs + 1 >= cap) {
                return false;
            }
            for (size_t i = 0; i < bs; i++) {
                dst[(*len)++] = '\\';
            }
            dst[(*len)++] = *p++;
        }
    }
    if (*len + 2 >= cap) {
        return false;
    }
    dst[(*len)++] = '"';
    dst[*len] = '\0';
    return true;
}

static void plat_set_err(char *buf, size_t size, const char *fmt, ...) {
    if (buf == NULL || size == 0) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    (void)vsnprintf(buf, size, fmt, args);
    va_end(args);
}

#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <inttypes.h>
#include <windows.h>

static bool append_win_arg(char *dst, size_t cap, size_t *len,
                           const char *arg) {
    return ward_plat_win_append_arg(dst, cap, len, arg);
}

static uint64_t win_splitmix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

int ward_plat_run_process(const char *program, char *const *argv,
                          char *err_buf, size_t err_buf_size) {
    if (err_buf != NULL && err_buf_size > 0) {
        err_buf[0] = '\0';
    }
    if (program == NULL || argv == NULL || argv[0] == NULL) {
        plat_set_err(err_buf, err_buf_size, "invalid process arguments");
        return -1;
    }

    char cmdline[8192];
    size_t cmd_len = 0;
    cmdline[0] = '\0';
    for (size_t i = 0; argv[i] != NULL; i++) {
        if (!append_win_arg(cmdline, sizeof(cmdline), &cmd_len, argv[i])) {
            plat_set_err(err_buf, err_buf_size, "command line too long");
            return -1;
        }
    }

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE h_read = NULL;
    HANDLE h_write = NULL;
    if (!CreatePipe(&h_read, &h_write, &sa, 0)) {
        plat_set_err(err_buf, err_buf_size, "CreatePipe() failed (%lu)",
                     (unsigned long)GetLastError());
        return -1;
    }
    (void)SetHandleInformation(h_read, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = h_write;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));

    BOOL ok = CreateProcessA(NULL, cmdline, NULL, NULL, TRUE, 0, NULL, NULL,
                             &si, &pi);
    CloseHandle(h_write);
    if (!ok) {
        DWORD err = GetLastError();
        CloseHandle(h_read);
        plat_set_err(err_buf, err_buf_size,
                     "failed to launch '%s' (error %lu)", program,
                     (unsigned long)err);
        return -1;
    }

    size_t used = 0;
    char drain[256];
    DWORD nread = 0;
    while (ReadFile(h_read, drain, (DWORD)sizeof(drain), &nread, NULL) &&
           nread > 0) {
        if (err_buf != NULL && err_buf_size > 1 && used + 1 < err_buf_size) {
            size_t avail = err_buf_size - 1 - used;
            size_t to_copy = (size_t)nread < avail ? (size_t)nread : avail;
            memcpy(err_buf + used, drain, to_copy);
            used += to_copy;
            err_buf[used] = '\0';
        }
    }
    CloseHandle(h_read);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    (void)GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (exit_code != 0 && err_buf != NULL && err_buf_size > 0 &&
        err_buf[0] == '\0') {
        plat_set_err(err_buf, err_buf_size, "'%s' exited with code %lu",
                     program, (unsigned long)exit_code);
    }
    return (int)exit_code;
}

int ward_plat_exec_binary_args(const char *bin_path, const char *const *args,
                               size_t arg_count, int *out_exit_code) {
    if (out_exit_code != NULL) {
        *out_exit_code = -1;
    }
    if (bin_path == NULL) {
        return -1;
    }

    char cmdline[8192];
    size_t cmd_len = 0;
    cmdline[0] = '\0';
    if (!append_win_arg(cmdline, sizeof(cmdline), &cmd_len, bin_path)) {
        return -1;
    }
    for (size_t i = 0; i < arg_count; i++) {
        const char *arg = (args != NULL && args[i] != NULL) ? args[i] : "";
        if (!append_win_arg(cmdline, sizeof(cmdline), &cmd_len, arg)) {
            return -1;
        }
    }

    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));

    if (!CreateProcessA(bin_path, cmdline, NULL, NULL, FALSE, 0, NULL, NULL,
                        &si, &pi)) {
        return -1;
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    BOOL got = GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (!got) {
        return -1;
    }
    if (out_exit_code != NULL) {
        *out_exit_code = (int)exit_code;
    }
    return 0;
}

int ward_plat_exec_binary(const char *bin_path, int *out_exit_code) {
    return ward_plat_exec_binary_args(bin_path, NULL, 0, out_exit_code);
}

bool ward_plat_is_dir(const char *path) {
    if (path == NULL) {
        return false;
    }
    DWORD attrs = GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool ward_plat_is_file(const char *path) {
    if (path == NULL) {
        return false;
    }
    DWORD attrs = GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

int ward_plat_mkdir(const char *path) {
    if (_mkdir(path) == 0) {
        return 0;
    }
    return errno == EEXIST ? 0 : -1;
}

int ward_plat_remove_file(const char *path) {
    return remove(path);
}

int ward_plat_rmdir(const char *path) {
    return _rmdir(path);
}

int ward_plat_rm_rf(const char *path) {
    DWORD attrs = GetFileAttributesA(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        DWORD err = GetLastError();
        return (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
                   ? 0
                   : -1;
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return remove(path);
    }

    char pattern[1024];
    (void)snprintf(pattern, sizeof(pattern), "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    int rc = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0 ||
                strcmp(fd.cFileName, "..") == 0) {
                continue;
            }
            char child[1024];
            (void)snprintf(child, sizeof(child), "%s\\%s", path, fd.cFileName);
            if (ward_plat_rm_rf(child) != 0) {
                rc = -1;
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    if (_rmdir(path) != 0) {
        rc = -1;
    }
    return rc;
}

int ward_plat_mkdtemp(const char *prefix, char *out_buf, size_t out_size) {
    if (prefix == NULL || out_buf == NULL || out_size < 32) {
        return -1;
    }
    char tmp_root[MAX_PATH];
    DWORD n = GetTempPathA((DWORD)sizeof(tmp_root), tmp_root);
    if (n == 0 || n >= sizeof(tmp_root)) {
        return -1;
    }
    static uint64_t counter = 0;
    DWORD pid = GetCurrentProcessId();
    LARGE_INTEGER qpc;
    qpc.QuadPart = 0;
    (void)QueryPerformanceCounter(&qpc);
    uint64_t seed = ((uint64_t)pid << 32) ^ (uint64_t)GetTickCount64() ^
                    (uint64_t)qpc.QuadPart ^ (uint64_t)(uintptr_t)&seed;
    for (unsigned int attempt = 0; attempt < 256; attempt++) {
        counter++;
        uint64_t rnd = win_splitmix64(seed ^ counter);
        int written = snprintf(out_buf, out_size, "%s%s%016" PRIx64, tmp_root,
                               prefix, rnd);
        if (written < 0 || (size_t)written >= out_size) {
            return -1;
        }
        if (CreateDirectoryA(out_buf, NULL)) {
            return 0;
        }
        if (GetLastError() != ERROR_ALREADY_EXISTS) {
            return -1;
        }
    }
    return -1;
}

bool ward_plat_realpath(const char *path, char *out_buf, size_t out_size) {
    if (path == NULL || out_buf == NULL || out_size == 0) {
        return false;
    }
    return _fullpath(out_buf, path, out_size) != NULL;
}

#else /* POSIX */

#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

int ward_plat_run_process(const char *program, char *const *argv,
                          char *err_buf, size_t err_buf_size) {
    if (err_buf != NULL && err_buf_size > 0) {
        err_buf[0] = '\0';
    }
    int err_pipe[2];
    if (pipe(err_pipe) != 0) {
        plat_set_err(err_buf, err_buf_size, "pipe() failed: %s",
                     strerror(errno));
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        plat_set_err(err_buf, err_buf_size, "fork() failed: %s",
                     strerror(errno));
        close(err_pipe[0]);
        close(err_pipe[1]);
        return -1;
    }

    if (pid == 0) {
        close(err_pipe[0]);
        (void)dup2(err_pipe[1], STDERR_FILENO);
        close(err_pipe[1]);
        execvp(program, argv);
        _exit(127);
    }

    close(err_pipe[1]);

    size_t used = 0;
    char drain[256];
    for (;;) {
        ssize_t n = read(err_pipe[0], drain, sizeof(drain));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        if (err_buf != NULL && err_buf_size > 1 && used + 1 < err_buf_size) {
            size_t avail = err_buf_size - 1 - used;
            size_t to_copy = (size_t)n < avail ? (size_t)n : avail;
            memcpy(err_buf + used, drain, to_copy);
            used += to_copy;
            err_buf[used] = '\0';
        }
    }
    close(err_pipe[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            plat_set_err(err_buf, err_buf_size, "waitpid() failed: %s",
                         strerror(errno));
            return -1;
        }
    }

    if (WIFEXITED(status)) {
        int code = WEXITSTATUS(status);
        if (code != 0 && err_buf != NULL && err_buf_size > 0 &&
            err_buf[0] == '\0') {
            plat_set_err(err_buf, err_buf_size, "'%s' exited with code %d",
                         program, code);
        }
        return code;
    }

    plat_set_err(err_buf, err_buf_size, "'%s' terminated abnormally", program);
    return -1;
}

int ward_plat_exec_binary_args(const char *bin_path, const char *const *args,
                               size_t arg_count, int *out_exit_code) {
    if (out_exit_code != NULL) {
        *out_exit_code = -1;
    }
    if (bin_path == NULL) {
        return -1;
    }

    char **argv = malloc((arg_count + 2) * sizeof(char *));
    if (argv == NULL) {
        return -1;
    }
    argv[0] = (char *)bin_path;
    for (size_t i = 0; i < arg_count; i++) {
        argv[i + 1] = (char *)((args != NULL && args[i] != NULL) ? args[i] : "");
    }
    argv[arg_count + 1] = NULL;

    pid_t pid = fork();
    if (pid < 0) {
        free(argv);
        return -1;
    }

    if (pid == 0) {
        execv(bin_path, argv);
        _exit(127);
    }

    free(argv);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }

    if (WIFEXITED(status)) {
        if (out_exit_code != NULL) {
            *out_exit_code = WEXITSTATUS(status);
        }
        return 0;
    }

    if (WIFSIGNALED(status) && out_exit_code != NULL) {
        *out_exit_code = 128 + WTERMSIG(status);
    }
    return -1;
}

int ward_plat_exec_binary(const char *bin_path, int *out_exit_code) {
    return ward_plat_exec_binary_args(bin_path, NULL, 0, out_exit_code);
}

bool ward_plat_is_dir(const char *path) {
    struct stat st;
    return path != NULL && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

bool ward_plat_is_file(const char *path) {
    struct stat st;
    return path != NULL && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

int ward_plat_mkdir(const char *path) {
    if (mkdir(path, 0755) == 0) {
        return 0;
    }
    return errno == EEXIST ? 0 : -1;
}

int ward_plat_remove_file(const char *path) {
    return unlink(path);
}

int ward_plat_rmdir(const char *path) {
    return rmdir(path);
}

int ward_plat_rm_rf(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        return errno == ENOENT ? 0 : -1;
    }
    if (!S_ISDIR(st.st_mode)) {
        return unlink(path);
    }
    DIR *d = opendir(path);
    if (d == NULL) {
        return -1;
    }
    struct dirent *ent;
    int rc = 0;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        char child[1024];
        (void)snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
        if (ward_plat_rm_rf(child) != 0) {
            rc = -1;
        }
    }
    closedir(d);
    if (rmdir(path) != 0) {
        rc = -1;
    }
    return rc;
}

int ward_plat_mkdtemp(const char *prefix, char *out_buf, size_t out_size) {
    if (prefix == NULL || out_buf == NULL || out_size < 16) {
        return -1;
    }
    const char *tmp_root = getenv("TMPDIR");
    if (tmp_root == NULL || tmp_root[0] == '\0') {
        tmp_root = "/tmp";
    }
    size_t root_len = strlen(tmp_root);
    while (root_len > 1 && tmp_root[root_len - 1] == '/') {
        root_len--;
    }
    int n = snprintf(out_buf, out_size, "%.*s/%sXXXXXX", (int)root_len,
                     tmp_root, prefix);
    if (n < 0 || (size_t)n >= out_size) {
        return -1;
    }
    return mkdtemp(out_buf) != NULL ? 0 : -1;
}

bool ward_plat_realpath(const char *path, char *out_buf, size_t out_size) {
    if (path == NULL || out_buf == NULL || out_size == 0) {
        return false;
    }
    char resolved[PATH_MAX];
    if (realpath(path, resolved) == NULL) {
        return false;
    }
    size_t len = strlen(resolved);
    if (len + 1 > out_size) {
        return false;
    }
    memcpy(out_buf, resolved, len + 1);
    return true;
}

#endif /* _WIN32 */
