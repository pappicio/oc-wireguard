/* oc_peer.h: where the other machine is. The same file is in every plugin in C.
 * The address comes from OpenCreator's own link ("oc-plugin link"), that keeps it up to date in <plugins>/.link.json:
 * no mDNS needed. opencreatorsoc.local and opencreatorsbc.local are only labels now. */
#ifndef OC_PEER_H
#define OC_PEER_H
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#define OC_NAME_PRINTER "opencreatorsoc.local"
#define OC_NAME_SBC "opencreatorsbc.local"

/* a string of a small JSON file, without escapes. 0 = found */
static inline int oc_peer_field(const char *path, const char *key, char *out, size_t cap)
{
    char text[4097], want[48];
    ssize_t n = 0, got;
    const char *p;
    size_t z;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    while (n < 4096 && (got = read(fd, text + n, (size_t)(4096 - n))) > 0) n += got;
    close(fd);
    text[n] = 0;
    snprintf(want, sizeof want, "\"%s\"", key);
    if (!(p = strstr(text, want))) return -1;
    p += strlen(want);
    p += strspn(p, " \t\r\n");
    if (*p++ != ':') return -1;
    p += strspn(p, " \t\r\n");
    if (*p++ != '"') return -1;
    z = strcspn(p, "\"\\");
    if (p[z] != '"' || !z || z >= cap) return -1;
    memcpy(out, p, z);
    out[z] = 0;
    return 0;
}

/* IPv4 of the SBC as the link knows it. 0 = found */
static inline int oc_peer_linked(char *ip, size_t cap)
{
    const char *path = getenv("OC_LINK_FILE");
    char key[256], at[INET_ADDRSTRLEN];
    struct in_addr a;
    if (!path || !*path) path = "/usr/data/opencreator/plugins/.link.json";
    if (oc_peer_field(path, "key", key, sizeof key) || oc_peer_field(path, "address", at, sizeof at)) return -1;
    if (inet_pton(AF_INET, at, &a) != 1 || strlen(at) >= cap) return -1;
    strcpy(ip, at);
    return 0;
}

/* the address saved by the API Server, if it is an IPv4: when neither the link nor mDNS answers. 0 = found */
static inline int oc_peer_saved(char *ip, size_t cap)
{
    const char *base = getenv("OC_API_BASE_DIR");
    char path[512], at[INET_ADDRSTRLEN];
    struct in_addr a;
    snprintf(path, sizeof path, "%s/api-server.json", base && *base ? base : "/usr/data/opencreator");
    if (oc_peer_field(path, "remote_host", at, sizeof at) || inet_pton(AF_INET, at, &a) != 1 || strlen(at) >= cap) return -1;
    strcpy(ip, at);
    return 0;
}

/* IPv4 of this machine. Nothing is sent. 0 = found */
static inline int oc_peer_own(char *ip, size_t cap)
{
    struct sockaddr_in to, me;
    socklen_t n = sizeof me;
    char at[INET_ADDRSTRLEN];
    int s, rc = -1;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons(9);
    inet_pton(AF_INET, oc_peer_linked(at, sizeof at) == 0 ? at : "192.0.2.1", &to.sin_addr);
    if ((s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0)) < 0) return -1;
    if (connect(s, (struct sockaddr *)&to, sizeof to) == 0 && getsockname(s, (struct sockaddr *)&me, &n) == 0 &&
        me.sin_addr.s_addr && inet_ntop(AF_INET, &me.sin_addr, ip, (socklen_t)cap))
        rc = 0;
    close(s);
    return rc;
}

/* one of the two names, without asking the network. 0 = found */
static inline int oc_peer_known(const char *host, char *ip, size_t cap)
{
    if (!strcasecmp(host, OC_NAME_SBC)) return oc_peer_linked(ip, cap);
    if (!strcasecmp(host, OC_NAME_PRINTER)) return oc_peer_own(ip, cap);
    return -1;
}
#endif
