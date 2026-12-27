// Loaded in front of the C library, this makes every name lookup hang for a
// while and then fail, as with a DNS server that never answers. Nothing is
// really looked up.
#include <netdb.h>
#include <unistd.h>

extern "C" int getaddrinfo(const char *, const char *, const addrinfo *, addrinfo **) {
    sleep(30);
    return EAI_AGAIN;
}
