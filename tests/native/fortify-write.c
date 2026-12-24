/* Android __fwrite_chk through bionic_translation: bionic's stderr (&__sF[2]) reaches the process's stderr, a real stream is written, an overflow aborts. */
#include <assert.h>
#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char **argv) {
    assert(argc == 2);
    const struct rlimit no_core = {0, 0};
    assert(setrlimit(RLIMIT_CORE, &no_core) == 0);
    void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    assert(library);
    size_t (*write_checked)(const void *, size_t, size_t, FILE *, size_t) = dlsym(library, "bionic___fwrite_chk");
    FILE **bionic_stderr = dlsym(library, "bionic_stderr");
    assert(write_checked && bionic_stderr);
    FILE *file = tmpfile();
    char buffer[7] = {0};
    assert(file && write_checked("abcdef", 2, 3, file, 6) == 3);
    rewind(file);
    assert(fread(buffer, 1, 6, file) == 6 && !strcmp(buffer, "abcdef"));

    int out[2], status = 0;
    assert(pipe(out) == 0);
    pid_t child = fork();  /* unmapped, glibc takes bionic's object as its own and crashes */
    assert(child >= 0);
    if (!child) {
        dup2(out[1], STDERR_FILENO);
        _exit(write_checked("hello\n", 1, 6, *bionic_stderr, 6) != 6);
    }
    close(out[1]);
    assert(waitpid(child, &status, 0) == child);
    if (!WIFEXITED(status) || WEXITSTATUS(status)) { printf("FAIL __fwrite_chk to bionic's stderr: wait status 0x%x\n", status); return 1; }
    char got[8] = {0};
    assert(read(out[0], got, sizeof got - 1) == 6 && !strcmp(got, "hello\n"));

    child = fork();
    assert(child >= 0);
    if (!child) { write_checked("abcdef", 1, 7, file, 6); _exit(1); }
    assert(waitpid(child, &status, 0) == child);
    assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    puts("PASS Android fwrite fortify ABI: a stream, bionic's stderr and real overflow abort");
    return 0;
}
