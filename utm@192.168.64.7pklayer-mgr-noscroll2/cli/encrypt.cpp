#include "encrypt.h"

#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include "stack.h"

namespace apklayer {

namespace {
const char* const kNames[] = {"app-data", "storage", "data"};
const char* const kUsage = "usage: encrypt enable [--remove-plaintext] | unlock | lock | status | disable | remove-plaintext";

std::string cipherDir(const std::string& root) { return join(root, ".enc/cipher"); }
std::string plainDir(const std::string& root) { return join(root, ".enc/plain"); }
bool enabled(const std::string& root) { return exists(join(cipherDir(root), "gocryptfs.conf")); }
bool isLink(const std::string& path) { struct stat st{}; return lstat(path.c_str(), &st) == 0 && S_ISLNK(st.st_mode); }

bool mounted(const std::string& root) {  // a mount has another device than the directory it covers
    struct stat a{}, b{};
    return stat(plainDir(root).c_str(), &a) == 0 && stat(root.c_str(), &b) == 0 && a.st_dev != b.st_dev;
}

// the passphrase from stdin: no echo on a terminal, asked twice when it is new
std::string readPassphrase(bool confirm) {
    bool tty = isatty(0);
    termios old{};
    if (tty) { tcgetattr(0, &old); termios t = old; t.c_lflag &= ~static_cast<tcflag_t>(ECHO); tcsetattr(0, TCSANOW, &t); }
    auto ask = [&](const char* prompt) {
        if (tty) fputs(prompt, stderr);
        char* line = nullptr;
        size_t cap = 0;
        ssize_t n = getline(&line, &cap, stdin);
        std::string s = n > 0 ? std::string(line, static_cast<size_t>(n)) : "";
        free(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (tty) fputc('\n', stderr);
        return s;
    };
    std::string pass = ask("Passphrase: ");
    if (confirm && tty && ask("Again: ") != pass) pass.clear();
    if (tty) tcsetattr(0, TCSANOW, &old);
    if (pass.empty()) die("no (or no matching) passphrase on stdin");
    return pass;
}

// gocryptfs with the passphrase on fd 3 (-passfile /dev/fd/3); its stdout (init prints the master key without -q) is dropped
int gocryptfs(std::vector<std::string> args, const std::string& pass) {
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) die("pipe failed");
    (void)!write(p[1], (pass + "\n").c_str(), pass.size() + 1);  // far below the pipe's size
    close(p[1]);
    args.insert(args.begin(), {"gocryptfs", "-q", "-nosyslog", "-passfile", "/dev/fd/3"});
    pid_t pid = fork();
    if (pid == 0) {
        if (p[0] == 3) fcntl(3, F_SETFD, 0); else dup2(p[0], 3);  // dup2 onto itself keeps O_CLOEXEC
        int nul = open("/dev/null", O_WRONLY);
        dup2(nul, 1);
        std::vector<char*> av;
        for (auto& a : args) av.push_back(a.data());
        av.push_back(nullptr);
        execvp("gocryptfs", av.data());
        _exit(127);
    }
    close(p[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}

int run(std::vector<std::string> argv) { Spawn s; s.argv = std::move(argv); return runAndWait(s); }

void requireTool() {
    if (run({"sh", "-c", "command -v gocryptfs >/dev/null && { command -v fusermount3 >/dev/null || command -v fusermount >/dev/null; }"}) != 0)
        die("gocryptfs and fuse3 are needed (apt install gocryptfs fuse3)");
}

void mount(const std::string& root, const std::string& pass) {
    if (mounted(root)) return;
    makeDirs(plainDir(root));
    int rc = gocryptfs({cipherDir(root), plainDir(root)}, pass);
    if (rc == 12) die("wrong passphrase");
    if (rc != 0) die("gocryptfs failed to mount (exit " + std::to_string(rc) + ")");
}

void unmount(const std::string& root) {
    if (mounted(root) && run({"fusermount3", "-u", plainDir(root)}) != 0 && run({"fusermount", "-u", plainDir(root)}) != 0)
        die("could not unmount " + plainDir(root) + " (an app still has files open? `apklayer stop` first)");
}

// from/. into to, then identical or an error (symlinks compared as links)
void copyVerified(const std::string& from, const std::string& to) {
    makeDirs(to);
    if (run({"cp", "-a", from + "/.", to}) != 0) die("copying " + from + " failed");
    if (run({"diff", "-r", "--no-dereference", from, to}) != 0) die("verification of " + to + " failed; the original stays");
}
}  // namespace

bool encryptedLocked(const std::string& root) { return enabled(root) && !mounted(root); }

int encryptCommand(const Layout& layout, const Instance& inst, const std::vector<std::string>& args) {
    const std::string& root = inst.root;
    const std::string sub = args.empty() ? "status" : args[0];
    if (args.size() > 2 || (args.size() == 2 && (args[1] != "--remove-plaintext" || sub != "enable"))) die(kUsage);
    const bool keep = args.size() != 2;
    if (sub == "status") {
        printf("encryption: %s\n", !enabled(root) ? "off" : mounted(root) ? "unlocked" : "locked");
        for (const char* n : kNames) if (exists(root + "/" + n + ".plaintext")) printf("plaintext copy left: %s.plaintext (apklayer encrypt remove-plaintext)\n", n);
        return 0;
    }
    if (sub == "remove-plaintext") {
        for (const char* n : kNames) removeTree(root + "/" + n + ".plaintext");
        return 0;
    }
    if (sub != "unlock" && sub != "lock" && sub != "enable" && sub != "disable") die(kUsage);
    requireTool();
    if (sub == "enable") {
        if (enabled(root)) die("encryption is already enabled for instance " + inst.id);
        if (exists(root + "/.enc")) die(root + "/.enc exists (a disabled or unfinished volume): not touching it");
        std::string pass = readPassphrase(true);
        stopStack(layout, inst);
        makeDirs(cipherDir(root));
        makeDirs(plainDir(root));
        if (int rc = gocryptfs({"-init", cipherDir(root)}, pass); rc != 0) die("gocryptfs -init failed (exit " + std::to_string(rc) + ")");
        mount(root, pass);
        for (const char* n : kNames) {  // copy and verify everything first: nothing of the original moves before all is checked
            std::string from = root + "/" + n, to = plainDir(root) + "/" + n;
            if (isDir(from) && !isLink(from)) copyVerified(from, to); else makeDirs(to);
        }
        for (const char* n : kNames) {
            std::string path = root + "/" + n;
            if (isDir(path) && !isLink(path) && rename(path.c_str(), (path + ".plaintext").c_str()) != 0) die("could not move " + path + " aside");
            if (symlink((std::string(".enc/plain/") + n).c_str(), path.c_str()) != 0) die("could not link " + path);
            if (!keep) removeTree(path + ".plaintext");
        }
        printf("apklayer: encryption enabled for instance %s%s\n", inst.id.c_str(), keep ? "; the old plaintext stays as *.plaintext (apklayer encrypt remove-plaintext)" : "");
        return 0;
    }
    if (!enabled(root)) die("encryption is not enabled for instance " + inst.id);
    if (sub == "unlock") {
        mount(root, readPassphrase(false));
        printf("apklayer: instance %s unlocked\n", inst.id.c_str());
    } else if (sub == "lock") {
        stopStack(layout, inst);
        unmount(root);
        printf("apklayer: instance %s locked\n", inst.id.c_str());
    } else {  // disable
        if (!mounted(root)) die("unlock the instance first");
        stopStack(layout, inst);
        for (const char* n : kNames) copyVerified(plainDir(root) + "/" + n, root + "/" + n + ".dec");
        for (const char* n : kNames) {
            std::string path = root + "/" + n;
            if (isLink(path)) unlink(path.c_str());
            if (rename((path + ".dec").c_str(), path.c_str()) != 0) die("could not put " + path + " back");
        }
        unmount(root);
        if (rename((root + "/.enc").c_str(), (root + "/.enc.disabled").c_str()) != 0) die("could not move .enc aside");
        printf("apklayer: encryption disabled for instance %s; the ciphertext stays in %s/.enc.disabled\n", inst.id.c_str(), root.c_str());
    }
    return 0;
}

}  // namespace apklayer
