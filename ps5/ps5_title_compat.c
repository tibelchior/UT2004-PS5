/* Title build only: POSIX functions the game and its libraries import that no module a
 * title loads exports. Linked against the SDK's stubs they would be null at run time and
 * the first call would jump to address 0 (PS5_Vulkan's tools/radv-link.sh has the story).
 * A payload gets them from the payload SDK's static libc instead.
 *
 * Local at link: a name the SDK's stub libraries also define must not be exported from the
 * title, and the title converter refuses exports. */
#include <sys/types.h>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <netdb.h>

#define LOCAL  /* kept out of the title's exports by the link's version script (build_headless.sh) */

/* The game's file shim matches Windows wildcards (FindFirstFile): '*' and '?', with
 * FNM_CASEFOLD or not. Brackets are ordinary characters, as they are on Windows. */
static int match(const char *p, const char *s, int fold) {
    for (;; ++p, ++s) {
        if (*p == '*') {
            while (*p == '*') ++p;
            if (!*p) return 1;
            for (; *s; ++s)
                if (match(p, s, fold)) return 1;
            return 0;
        }
        if (!*s) return !*p;
        if (*p == '?') continue;
        if (fold ? tolower((unsigned char)*p) != tolower((unsigned char)*s) : *p != *s) return 0;
    }
}

LOCAL int fnmatch(const char *pattern, const char *string, int flags) {
    return match(pattern, string, (flags & FNM_CASEFOLD) != 0) ? 0 : FNM_NOMATCH;
}

/* FFmpeg's and libc++'s logging ask before colouring output: never a terminal. */
LOCAL int isatty(int fd) {
    (void)fd;
    errno = ENOTTY;
    return 0;
}

/* FFmpeg's and RADV's temporary files: the six X's replaced until a new file opens. */
LOCAL int mkstemp(char *template) {
    static unsigned counter;
    const size_t n = strlen(template);
    if (n < 6 || strcmp(template + n - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        return -1;
    }
    for (int attempt = 0; attempt < 1000; ++attempt) {
        unsigned v = (unsigned)getpid() * 2654435761u + ++counter * 40503u;
        for (int i = 0; i < 6; ++i, v /= 36) template[n - 6 + i] = "0123456789abcdefghijklmnopqrstuvwxyz"[v % 36];
        const int fd = open(template, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0 || errno != EEXIST) return fd;
    }
    errno = EEXIST;
    return -1;
}

/* Referenced by library code this game does not reach (std::filesystem's link calls, SDL's
 * process launcher, the driver's and SDL's path lookups): each fails as POSIX lets it. */
LOCAL ssize_t readlink(const char *path, char *buffer, size_t size) {
    (void)path, (void)buffer, (void)size;
    errno = EINVAL;  /* not a symbolic link */
    return -1;
}
LOCAL int link(const char *from, const char *to) {
    (void)from, (void)to;
    errno = ENOSYS;
    return -1;
}
LOCAL int symlink(const char *target, const char *path) {
    (void)target, (void)path;
    errno = ENOSYS;
    return -1;
}
LOCAL long pathconf(const char *path, int name) {
    (void)path, (void)name;
    errno = EINVAL;  /* no limit known for the name */
    return -1;
}
LOCAL pid_t setsid(void) {
    errno = ENOSYS;
    return -1;
}
LOCAL pid_t vfork(void) {
    errno = ENOSYS;
    return -1;
}

/* The console's libc exports these, but the memory they return is from libc's own heap, and
 * the title's free is the platform's heap in direct memory (the link's --wrap=free): freeing
 * one there crashed inside mspace_free. Here they allocate with the title's malloc. */
LOCAL char *strdup(const char *s) {
    const size_t n = strlen(s) + 1;
    char *copy = malloc(n);
    return copy ? memcpy(copy, s, n) : NULL;
}
LOCAL char *strndup(const char *s, size_t limit) {
    size_t n = 0;
    while (n < limit && s[n]) ++n;
    char *copy = malloc(n + 1);
    if (!copy) return NULL;
    memcpy(copy, s, n);
    copy[n] = 0;
    return copy;
}
LOCAL int vasprintf(char **out, const char *format, va_list args) {
    va_list again;
    va_copy(again, args);
    const int n = vsnprintf(NULL, 0, format, again);
    va_end(again);
    *out = n < 0 ? NULL : malloc((size_t)n + 1);
    if (!*out) return -1;
    return vsnprintf(*out, (size_t)n + 1, format, args);
}
LOCAL int asprintf(char **out, const char *format, ...) {
    va_list args;
    va_start(args, format);
    const int n = vasprintf(out, format, args);
    va_end(args);
    return n;
}

/* A contended pthread mutex costs the console about 3.5 microseconds a lock (four threads on
 * one mutex: ps5::benchmark): the waiter sleeps in the kernel and is woken again. The game's
 * critical sections and the heap's locks are held for far less than that, so try for a short
 * while before sleeping (linked with --wrap=pthread_mutex_lock). */
extern int __real_pthread_mutex_lock(pthread_mutex_t *m);
LOCAL int __wrap_pthread_mutex_lock(pthread_mutex_t *m) {
    for (int i = 0; i < 300; ++i) {
        if (pthread_mutex_trylock(m) == 0) return 0;
        __builtin_ia32_pause();
    }
    return __real_pthread_mutex_lock(m);
}

/* SDL's open-URL helper (and the engine's launch-a-browser calls) would fork and exec; the console cannot. */
LOCAL int execl(const char *path, const char *arg, ...) {
    (void)path, (void)arg;
    errno = ENOSYS;
    return -1;
}
LOCAL int execlp(const char *file, const char *arg, ...) {
    (void)file, (void)arg;
    errno = ENOSYS;
    return -1;
}

LOCAL pid_t fork(void) {
    errno = ENOSYS;
    return -1;
}

/* gethostbyname is not exported by the console's libc; the engine itself uses getaddrinfo (below). */
LOCAL struct hostent *gethostbyname(const char *name) {
    (void)name;
    return NULL;
}

LOCAL char *strcasestr(const char *haystack, const char *needle) {
    const size_t n = strlen(needle);
    if (!n) return (char *)haystack;
    for (; *haystack; ++haystack) {
        size_t i = 0;
        while (i < n && haystack[i] && tolower((unsigned char)haystack[i]) == tolower((unsigned char)needle[i])) ++i;
        if (i == n) return (char *)haystack;
    }
    return NULL;
}


/* UT2004's crash handler and home folder lookup; neither is available (or needed) on the console. */
#include <pwd.h>
LOCAL struct passwd *getpwuid(uid_t uid) {
    (void)uid;
    return NULL;
}

LOCAL char **backtrace_symbols(void *const *buffer, int size) {
    static char unknown[] = "?";
    static char *table[64];
    (void)buffer;
    for (int i = 0; i < size && i < 64; ++i) table[i] = unknown;
    return table;
}

LOCAL const char *gai_strerror(int code) {
    (void)code;
    return "name lookup failed";
}

/* ---- Host name lookup (online play: master servers and servers by name) ------------------------------------
 * The toolkit binds getaddrinfo to a version that refuses every lookup; title.sh rebinds it to this one, which
 * asks the console's resolver (libSceNet). IPv4 only, which is all the engine uses. */
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/socket.h>

int sceNetInit(void);
int sceNetPoolCreate(const char *, int, int);
int sceNetPoolDestroy(int);
int sceNetResolverCreate(const char *, int, int);
int sceNetResolverDestroy(int);
int sceNetResolverStartNtoa(int, const char *, uint32_t *, int, int, int);

static int resolve_name(const char *name, uint32_t *addr) {
    sceNetInit(); /* harmless when the network library is already up */
    const int pool = sceNetPoolCreate("ut2004dns", 0x4000, 0);
    int rc = pool, resolver = -1;
    if (pool >= 0) rc = resolver = sceNetResolverCreate("ut2004dns", pool, 0);
    if (resolver >= 0) rc = sceNetResolverStartNtoa(resolver, name, addr, 0, 0, 0);
    if (resolver >= 0) sceNetResolverDestroy(resolver);
    if (pool >= 0) sceNetPoolDestroy(pool);
    return rc;
}

struct ut_addrinfo {
    struct addrinfo ai;
    struct sockaddr_in sa;
};

int ut_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res) {
    uint32_t addr = htonl(hints && (hints->ai_flags & AI_PASSIVE) ? INADDR_ANY : INADDR_LOOPBACK);
    int port = 0;
    *res = NULL;
    if (service) {
        if (!strcmp(service, "http")) port = 80;
        else if (!strcmp(service, "https")) port = 443;
        else port = atoi(service);
    }
    if (node && *node) {
        addr = inet_addr(node);
        if (addr == INADDR_NONE) {
            const int rc = resolve_name(node, &addr);
            if (rc < 0) {
                fprintf(stderr, "[ps5-net] lookup of %s failed (0x%08x)\n", node, (unsigned)rc);
                return EAI_NONAME;
            }
            const unsigned char *b = (const unsigned char *)&addr;
            fprintf(stderr, "[ps5-net] %s is %u.%u.%u.%u\n", node, b[0], b[1], b[2], b[3]);
        }
    }
    struct ut_addrinfo *r = calloc(1, sizeof *r);
    if (!r) return EAI_MEMORY;
    r->sa.sin_len = sizeof r->sa;
    r->sa.sin_family = AF_INET;
    r->sa.sin_port = htons((uint16_t)port);
    r->sa.sin_addr.s_addr = addr;
    r->ai.ai_family = AF_INET;
    r->ai.ai_socktype = hints && hints->ai_socktype ? hints->ai_socktype : SOCK_STREAM;
    r->ai.ai_protocol = hints ? hints->ai_protocol : 0;
    r->ai.ai_addrlen = sizeof r->sa;
    r->ai.ai_addr = (struct sockaddr *)&r->sa;
    *res = &r->ai;
    return 0;
}

void ut_freeaddrinfo(struct addrinfo *res) { free(res); }
