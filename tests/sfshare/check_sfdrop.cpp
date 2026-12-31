// SPDX-License-Identifier: GPL-3.0-only
// Checks tools/haiku/sfdrop.h, the file half of drag and drop with Haiku, against the real src/dav.c and src/drop.c.
#include "../../tools/haiku/sfdrop.h"
#include <netinet/tcp.h>
#include <thread>
extern "C" {
#include "../../src/dav.h"
#include "../../src/drop.h"
}
using sf::string;
static int checks, failed;
#define CHECK(x) do { checks++; if (!(x)) failed++, printf("line %d: %s\n", __LINE__, #x); } while (0)
// A transfer that should work. The error says where it broke: EIO is a refusal by the server, others are the connection's.
static bool went(int r, const sf::Courier &c, int line) {
    if (r) printf("line %d: transfer of %s: %s (%d)\n", line, c.problem.c_str(), sf::error_text(r), r);
    return !r;
}
#define WENT(x) went(x, c, __LINE__)

static string T;
static void put(const string &path, const string &text) {
    FILE *f = fopen(path.c_str(), "w");
    if (!f || fwrite(text.data(), 1, text.size(), f) != text.size() || fclose(f)) abort();
}
static string get(const string &path) {
    string s;
    char b[65536];
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return "(none)";
    for (size_t n; (n = fread(b, 1, sizeof b, f));) s.append(b, n);
    fclose(f);
    return s;
}
static bool there(const string &path) { struct stat st; return !lstat(path.c_str(), &st); }

int main() {
    signal(SIGPIPE, SIG_IGN);
    char tmp[] = "/tmp/sfdrop.XXXXXX";
    T = mkdtemp(tmp);
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {};
    socklen_t len = sizeof a;
    a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 64) || getsockname(s, (struct sockaddr *)&a, &len)) return 1;
    std::thread([s] { for (int fd; (fd = accept(s, nullptr, nullptr)) >= 0;) dav_start(fd, ""); }).detach(); // nothing shared
    sf::Options o;
    o.host = "127.0.0.1", o.port = ntohs(a.sin_port);
    sf::Courier c(o);

    string big(5 << 20, 'x'), odd = "a & b <c> 100% \xc3\xa9#?.txt";
    for (size_t i = 0; i < big.size(); i++) big[i] = (char)(i * 7 + i / 251);
    mkdir((T + "/src").c_str(), 0755), mkdir((T + "/src/dir").c_str(), 0755), mkdir((T + "/src/dir/empty").c_str(), 0755);
    put(T + "/src/big", big), put(T + "/src/" + odd, "odd"), put(T + "/src/dir/zero", ""), put(T + "/src/dir/" + odd, "in");

    // From the Mac
    string p1 = T + "/src/big", p2 = T + "/src/" + odd, p3 = T + "/src/dir";
    const char *paths[] = {p1.c_str(), p2.c_str(), p3.c_str()};
    char *batch = drop_stage(paths, 3);
    CHECK(batch);
    string id(batch, 7), in = T + "/in";
    mkdir(in.c_str(), 0755);
    CHECK(WENT(c.fetch("/_drop/" + id + "/big", in + "/big")) && get(in + "/big") == big);
    CHECK(WENT(c.fetch("/_drop/" + id + "/" + odd, in + "/" + odd)) && get(in + "/" + odd) == "odd");
    CHECK(WENT(c.fetch("/_drop/" + id + "/dir", in + "/dir")) && get(in + "/dir/" + odd) == "in" && get(in + "/dir/zero").empty() && there(in + "/dir/empty"));
    CHECK(c.fetch("/_drop/" + id + "/big", in + "/big") && !there(in + "/big.x")); // taken
    CHECK(c.fetch("/_drop/" + id + "/gone", in + "/gone") && !there(in + "/gone"));
    string placed;
    mkdir((T + "/to").c_str(), 0755);
    put(T + "/to/a.txt", "old"), put(T + "/n1", "1"), put(T + "/n2", "2"), put(T + "/n3", "3");
    CHECK(!sf::place_unique(T + "/n1", T + "/to", "a.txt", placed) && placed == T + "/to/a 2.txt" && get(placed) == "1");
    CHECK(!sf::place_unique(T + "/n2", T + "/to", "a.txt", placed) && placed == T + "/to/a 3.txt" && get(T + "/to/a.txt") == "old");
    CHECK(!sf::place_unique(T + "/n3", T + "/to", ".hid", placed) && placed == T + "/to/.hid");
    string longest = "a"; // 255 bytes, and a cut two bytes from the end would split a character
    for (int i = 0; i < 125; i++) longest += "\xc3\xa9";
    put(T + "/n4", "4"), put(T + "/n5", "5"), put(T + "/to/" + longest + ".txt", "old");
    CHECK(!sf::place_unique(T + "/n4", T + "/to", longest + ".txt", placed) && placed == T + "/to/" + longest.substr(0, 249) + " 2.txt" && get(placed) == "4");
    CHECK(!sf::place_unique(T + "/n5", T + "/to", string(255, 'b'), placed) && placed == T + "/to/" + string(255, 'b'));
    drop_done(id.c_str());
    CHECK(c.fetch("/_drop/" + id + "/dir", in + "/dir2") && !there(in + "/dir2"));

    // To the Mac
    string lines, out = string(drop_root()) + "/";
    std::vector<string> all = {p1, p2, p3};
    CHECK(!c.describe(all, lines) && lines == "\nFbig\nF" + odd + "\nDdir");
    CHECK(WENT(c.send("0123abcd", all)));
    CHECK(drop_claim("0123abcd") && get(out + "0123abcd/big") == big && get(out + "0123abcd/" + odd) == "odd" && there(out + "0123abcd/dir/empty") &&
          get(out + "0123abcd/dir/" + odd) == "in" && get(out + "0123abcd/dir/zero").empty());
    CHECK(c.send("0123abcd", {p1})); // claimed: nothing more goes in
    drop_discard_out("0123abce");
    CHECK(c.send("0123abce", {p1})); // the Mac gave up on it
    symlink("big", (T + "/src/link").c_str());
    put(T + "/src/a:b", ""), put(T + "/src/in", "");
    mkdir((T + "/x").c_str(), 0755), put(T + "/x/IN", "");
    CHECK(c.describe({T + "/src/link"}, lines) && c.problem == "link");
    CHECK(c.describe({T + "/src/a:b"}, lines) && c.describe({T + "/src/in", T + "/x/IN"}, lines) && c.describe({}, lines) && c.describe({T + "/nope"}, lines));
    symlink("zero", (T + "/src/dir/link").c_str());
    CHECK(c.send("0123abcf", {p3}) && c.problem == "link"); // never part of a folder without saying so
    CHECK(!c.describe({p1, p3}, lines, false) && lines == "\nbig\ndir");

    uint64_t was = sf::tree_stamp(p3);
    CHECK(sf::tree_stamp(p3) == was);
    put(p3 + "/" + odd, "changed");
    CHECK(sf::tree_stamp(p3) != was);

    // Stopped in the middle of one big file, both ways
    string p5 = T + "/src/huge";
    int fd = open(p5.c_str(), O_CREAT | O_RDWR, 0600);
    CHECK(fd >= 0 && !ftruncate(fd, 8ll << 30)); // sparse
    close(fd);
    std::thread later([&] { usleep(100000); c.stop = true; });
    long long t = sf::now_ms();
    int r = c.send("0123abd1", {p5});
    if (r != sf::fail(EINTR)) went(r, c, __LINE__);
    CHECK(r == sf::fail(EINTR) && sf::now_ms() - t < 2000);
    later.join();
    c.stop = false;
    CHECK(WENT(c.send("0123abd2", {p2}))); // and it works again after
    unlink(p5.c_str());
    c.stop = true;
    CHECK(c.fetch("/_drop/" + id, in + "/s") && c.send("0123abd0", {p1}));

    sf::remove_tree(T + "/src/link");
    CHECK(there(p1));
    sf::remove_tree(T);
    CHECK(!there(T));
    printf(failed ? "SFDROP FAILED %d of %d checks\n" : "SFDROP OK %2$d checks\n", failed, checks);
    fflush(stdout);
    free(batch);
    return failed != 0;
}
