/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "tun.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fib_rules.h>
#include <linux/if_tun.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#define TABLE 7410
/* Before main */
#define PREF_FROM 9000
#define PREF_DNS 9001
#define PREF_BLOCK 9002
/* After main and default: only what they have no route for */
#define PREF_LAST 32800

struct req {
    struct nlmsghdr n;
    union {
        struct rtmsg rt;
        struct fib_rule_hdr rule;
        struct ifaddrmsg addr;
    };
    uint8_t attrs[256];
};

static int ifindex;

static void attr(struct req *r, int type, const void *data, size_t len)
{
    struct rtattr *a = (struct rtattr *)((uint8_t *)&r->n + NLMSG_ALIGN(r->n.nlmsg_len));

    a->rta_type = type;
    a->rta_len = RTA_LENGTH(len);
    memcpy(RTA_DATA(a), data, len);
    r->n.nlmsg_len = NLMSG_ALIGN(r->n.nlmsg_len) + RTA_ALIGN(a->rta_len);
}

static void attr32(struct req *r, int type, uint32_t v)
{
    attr(r, type, &v, sizeof(v));
}

static int talk(struct req *r)
{
    struct sockaddr_nl sa = { .nl_family = AF_NETLINK };
    uint8_t buf[1024];
    struct nlmsghdr *n = (struct nlmsghdr *)buf;
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE), err = -1;
    ssize_t len;

    if (fd < 0)
        return -1;
    r->n.nlmsg_flags |= NLM_F_REQUEST | NLM_F_ACK;
    if (sendto(fd, r, r->n.nlmsg_len, 0, (struct sockaddr *)&sa, sizeof(sa)) > 0 &&
        (len = recv(fd, buf, sizeof(buf), 0)) >= (ssize_t)NLMSG_LENGTH(sizeof(struct nlmsgerr)) &&
        n->nlmsg_type == NLMSG_ERROR) {
        errno = -((struct nlmsgerr *)NLMSG_DATA(n))->error;
        err = errno ? -1 : 0;
    }
    close(fd);
    return err;
}

static int rule(bool add, uint32_t pref, uint8_t action, uint32_t src, uint32_t dst, const struct fib_rule_uid_range *u)
{
    struct req r = { .n.nlmsg_len = NLMSG_LENGTH(sizeof(struct fib_rule_hdr)),
                     .n.nlmsg_type = add ? RTM_NEWRULE : RTM_DELRULE,
                     .n.nlmsg_flags = add ? NLM_F_CREATE | NLM_F_EXCL : 0 };

    r.rule.family = AF_INET;
    r.rule.action = add ? action : FR_ACT_UNSPEC;
    attr32(&r, FRA_PRIORITY, pref);
    if (add && src) {
        r.rule.src_len = 32;
        attr32(&r, FRA_SRC, htonl(src));
    }
    if (add && dst) {
        r.rule.dst_len = TUN_NET_BITS;
        attr32(&r, FRA_DST, htonl(dst));
    }
    if (add && action == FR_ACT_TO_TBL)
        attr32(&r, FRA_TABLE, TABLE);
    if (add && u)
        attr(&r, FRA_UID_RANGE, u, sizeof(*u));
    return talk(&r);
}

static void rules_clear(void)
{
    static const uint32_t prefs[] = { PREF_FROM, PREF_DNS, PREF_BLOCK, PREF_LAST };

    for (unsigned i = 0; i < sizeof(prefs) / sizeof(*prefs); i++)
        while (!rule(false, prefs[i], 0, 0, 0, NULL))
            ;
}

int tun_open(const char *name)
{
    struct ifreq ifr = { .ifr_flags = IFF_TUN | IFF_NO_PI };
    struct req a = { .n.nlmsg_len = NLMSG_LENGTH(sizeof(struct ifaddrmsg)),
                     .n.nlmsg_type = RTM_NEWADDR,
                     .n.nlmsg_flags = NLM_F_CREATE | NLM_F_REPLACE };
    struct req t = { .n.nlmsg_len = NLMSG_LENGTH(sizeof(struct rtmsg)),
                     .n.nlmsg_type = RTM_NEWROUTE,
                     .n.nlmsg_flags = NLM_F_CREATE | NLM_F_REPLACE };
    char path[80];
    int fd = open("/dev/net/tun", O_RDWR | O_CLOEXEC | O_NONBLOCK), s, v6;

    if (fd < 0)
        return -1;
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", name);
    if (ioctl(fd, TUNSETIFF, &ifr) < 0)
        goto err;
    ifindex = if_nametoindex(name);

    /* before it comes up: no router solicitations of its own */
    snprintf(path, sizeof(path), "/proc/sys/net/ipv6/conf/%s/disable_ipv6", name);
    if ((v6 = open(path, O_WRONLY | O_CLOEXEC)) >= 0) {
        if (write(v6, "1", 1) < 0)
            fprintf(stderr, "%s: %m\n", path);
        close(v6);
    }

    s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0)
        goto err;
    ifr.ifr_mtu = TUN_MTU;
    if (ioctl(s, SIOCSIFMTU, &ifr) < 0)
        fprintf(stderr, "mtu: %m\n");
    ifr.ifr_flags = IFF_UP | IFF_RUNNING | IFF_POINTOPOINT | IFF_NOARP;
    if (ioctl(s, SIOCSIFFLAGS, &ifr) < 0) {
        close(s);
        goto err;
    }
    close(s);

    a.addr.ifa_family = AF_INET;
    a.addr.ifa_prefixlen = 32;
    a.addr.ifa_index = ifindex;
    attr32(&a, IFA_LOCAL, htonl(TUN_ADDR));
    attr32(&a, IFA_ADDRESS, htonl(TUN_ADDR));

    t.rt.rtm_family = AF_INET;
    t.rt.rtm_table = RT_TABLE_UNSPEC;
    t.rt.rtm_protocol = RTPROT_STATIC;
    t.rt.rtm_scope = RT_SCOPE_LINK;
    t.rt.rtm_type = RTN_UNICAST;
    attr32(&t, RTA_TABLE, TABLE);
    attr32(&t, RTA_OIF, ifindex);
    attr32(&t, RTA_PREFSRC, htonl(TUN_ADDR));

    rules_clear();
    if (talk(&a) < 0 || talk(&t) < 0 || rule(true, PREF_FROM, FR_ACT_TO_TBL, TUN_ADDR, 0, NULL) < 0 ||
        rule(true, PREF_BLOCK, FR_ACT_UNREACHABLE, 0, TUN_NET, NULL) < 0)
        goto err;
    return fd;
err:
    fprintf(stderr, "%s: %m\n", name);
    close(fd);
    return -1;
}

int tun_route(bool on, uint32_t uid_first, uint32_t uid_last)
{
    struct fib_rule_uid_range u = { uid_first, uid_last };

    if (!on) {
        rule(false, PREF_DNS, 0, 0, 0, NULL);
        rule(false, PREF_LAST, 0, 0, 0, NULL);
        return 0;
    }
    if (rule(true, PREF_DNS, FR_ACT_TO_TBL, 0, TUN_NET, &u) < 0 && errno != EEXIST)
        return -1;
    if (rule(true, PREF_LAST, FR_ACT_TO_TBL, 0, 0, &u) < 0 && errno != EEXIST)
        return -1;
    return 0;
}

void tun_close(void)
{
    rules_clear();
}
