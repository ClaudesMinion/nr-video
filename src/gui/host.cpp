// nr-video-host: started by the browser for its helper extension. Hands each message on to the app's local socket, one per line.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
int main() {
    std::signal(SIGPIPE, SIG_IGN);
    const char* dir = std::getenv("XDG_RUNTIME_DIR");
    if (!dir) return 1;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::snprintf(a.sun_path, sizeof a.sun_path, "%s/nr-video.sock", dir);
    int s = -1;
    uint32_t n;
    std::string m;
    while (fread(&n, 4, 1, stdin) == 1 && n < 1u << 20) {
        m.resize(n);
        if (n && fread(m.data(), 1, n, stdin) != n) break;
        m += '\n';
        for (int tries = 0; tries < 2; ++tries) {
            if (s < 0) {
                s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
                if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a)) { close(s); s = -1; break; }   // the app is not running
            }
            if (send(s, m.data(), m.size(), MSG_NOSIGNAL) == ssize_t(m.size())) break;
            close(s); s = -1;
        }
    }
}
