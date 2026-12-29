#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include <pthread.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define PORT 20000
#define BUFSIZE 1024

int recvfd = -1;
int sendfd = -1;
int joined = 0;
struct ip_mreq group_mreq;


char *trim(char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;

    char *end = s + strlen(s);

    while (end > s && (end[-1] == ' ' || end[-1] == '\t'))
        *--end = '\0';

    return s;
}


void *recv_thread(void *arg)
{
    (void)arg;

    char buf[BUFSIZE];
    struct sockaddr_in from;
    socklen_t fromlen;

    while (1)
    {
        fromlen = sizeof(from);
        memset(buf, 0, sizeof(buf));

        ssize_t n = recvfrom(recvfd, buf, sizeof(buf) - 1, 0,
                             (struct sockaddr *)&from, &fromlen);

        if (n < 0)
        {
            perror("recvfrom");
            continue;
        }

        buf[n] = '\0';

        char ip[INET_ADDRSTRLEN];

        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));

        printf("\n[Recv] %s:%d: %s\n", ip, ntohs(from.sin_port), buf);
        fflush(stdout);
    }

    return NULL;
}


int check_unicast_ip(const char *s, struct in_addr *addr)
{
    if (inet_pton(AF_INET, s, addr) != 1)
        return -1;

    uint32_t host = ntohl(addr->s_addr);

    if (host == 0 || host == 0xFFFFFFFFu)
        return -1;

    if ((host >> 24) >= 224)
        return -1;

    return 0;
}


int check_group_ip(const char *s, struct in_addr *addr)
{
    if (inet_pton(AF_INET, s, addr) != 1)
        return -1;

    if (!IN_MULTICAST(ntohl(addr->s_addr)))
        return -1;

    return 0;
}


int send_msg(struct in_addr dest, const char *msg)
{
    struct sockaddr_in addr = {0};

    addr.sin_family = AF_INET;
    addr.sin_addr = dest;
    addr.sin_port = htons(PORT);

    ssize_t n = sendto(sendfd, msg, strlen(msg), 0,
                       (struct sockaddr *)&addr, sizeof(addr));

    if (n < 0)
    {
        perror("sendto");
        return -1;
    }

    return 0;
}


int join_group(const char *ip)
{
    struct in_addr addr;

    if (check_group_ip(ip, &addr) < 0)
    {
        printf("无效的多播组地址: %s\n", ip);
        return -1;
    }

    if (joined)
        setsockopt(recvfd, IPPROTO_IP, IP_DROP_MEMBERSHIP,
                   (char *)&group_mreq, sizeof(group_mreq));

    memset(&group_mreq, 0, sizeof(group_mreq));
    group_mreq.imr_multiaddr = addr;
    group_mreq.imr_interface.s_addr = htonl(INADDR_ANY);

    if (setsockopt(recvfd, IPPROTO_IP, IP_ADD_MEMBERSHIP,
                   (char *)&group_mreq, sizeof(group_mreq)) < 0)
    {
        perror("IP_ADD_MEMBERSHIP");
        joined = 0;
        return -1;
    }

    joined = 1;
    printf("[Join] %s\n", ip);

    return 0;
}


int drop_group(void)
{
    if (!joined)
    {
        printf("还没有加入多播组。\n");
        return -1;
    }

    if (setsockopt(recvfd, IPPROTO_IP, IP_DROP_MEMBERSHIP,
                   (char *)&group_mreq, sizeof(group_mreq)) < 0)
    {
        perror("IP_DROP_MEMBERSHIP");
        return -1;
    }

    joined = 0;
    printf("[Drop] %s\n", inet_ntoa(group_mreq.imr_multiaddr));

    return 0;
}


void show_help(void)
{
    printf("bcast <消息>            以广播方式发送消息\n");
    printf("mcast <组地址> <消息>    向多播组发送消息\n");
    printf("ucast <IP地址> <消息>    向指定主机发送消息\n");
    printf("jgrp <组地址>           加入多播组\n");
    printf("dgrp                    退出当前多播组\n");
    printf("exit                    退出程序\n");
    printf("help                    显示本帮助\n");
}


typedef enum {
    CMD_UNKNOWN = 0,
    CMD_BCAST,
    CMD_MCAST,
    CMD_UCAST,
    CMD_JGRP,
    CMD_DGRP,
    CMD_HELP,
    CMD_EXIT
} cmd_t;

static const struct {
    const char *name;
    cmd_t cmd;
} cmd_table[] = {
    {"bcast", CMD_BCAST},
    {"mcast", CMD_MCAST},
    {"ucast", CMD_UCAST},
    {"jgrp",  CMD_JGRP},
    {"dgrp",  CMD_DGRP},
    {"help",  CMD_HELP},
    {"exit",  CMD_EXIT},
};


cmd_t parse_cmd(const char *s)
{
    char lower[16];
    int i = 0;

    while (*s && i < (int)sizeof(lower) - 1)
    {
        lower[i++] = (char)tolower((unsigned char)*s);
        s++;
    }

    lower[i] = '\0';

    for (int k = 0; k < (int)(sizeof(cmd_table) / sizeof(cmd_table[0])); k++)
    {
        if (strcmp(lower, cmd_table[k].name) == 0)
            return cmd_table[k].cmd;
    }

    return CMD_UNKNOWN;
}


int handle_command(char *line)
{
    char *p = trim(line);

    if (*p == '\0')
        return 0;

    char cmd[16];
    int i = 0;

    while (*p && *p != ' ' && *p != '\t' && i < (int)sizeof(cmd) - 1)
        cmd[i++] = *p++;

    cmd[i] = '\0';
    p = trim(p);

    switch (parse_cmd(cmd))
    {
    case CMD_BCAST:
    {
        if (*p == '\0')
        {
            printf("用法: bcast <消息>\n");
            return 0;
        }

        struct in_addr dest;
        dest.s_addr = htonl(INADDR_BROADCAST);

        if (send_msg(dest, p) == 0)
            printf("[Send] broadcast to 255.255.255.255:%d: %s\n", PORT, p);
        break;
    }
    case CMD_MCAST:
    {
        char *group = p;
        char *msg = p;

        while (*msg && *msg != ' ' && *msg != '\t')
            msg++;

        if (*msg)
            *msg++ = '\0';

        msg = trim(msg);

        if (*group == '\0' || *msg == '\0')
        {
            printf("用法: mcast <组地址> <消息>\n");
            return 0;
        }

        struct in_addr dest;

        if (check_group_ip(group, &dest) < 0)
        {
            printf("无效的多播组地址: %s\n", group);
            return 0;
        }

        if (send_msg(dest, msg) == 0)
            printf("[Send] multicast to %s:%d: %s\n", group, PORT, msg);
        break;
    }
    case CMD_UCAST:
    {
        char *host = p;
        char *msg = p;

        while (*msg && *msg != ' ' && *msg != '\t')
            msg++;

        if (*msg)
            *msg++ = '\0';

        msg = trim(msg);

        if (*host == '\0' || *msg == '\0')
        {
            printf("用法: ucast <IP地址> <消息>\n");
            return 0;
        }

        struct in_addr dest;

        if (check_unicast_ip(host, &dest) < 0)
        {
            printf("无效的单播 IP 地址: %s\n", host);
            return 0;
        }

        if (send_msg(dest, msg) == 0)
            printf("[Send] unicast to %s:%d: %s\n", host, PORT, msg);
        break;
    }
    case CMD_JGRP:
        if (*p == '\0')
            printf("用法: jgrp <组地址>\n");
        else
            join_group(p);
        break;
    case CMD_DGRP:
        drop_group();
        break;
    case CMD_HELP:
        show_help();
        break;
    case CMD_EXIT:
        return 1;
    default:
        printf("未知命令: %s，输入 help 查看帮助。\n", cmd);
        break;
    }

    return 0;
}

int main()
{
    recvfd = socket(AF_INET, SOCK_DGRAM, 0);

    if (recvfd < 0)
    {
        perror("socket");
        exit(1);
    }

    int opt = 1;


    setsockopt(recvfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in local = {0};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = htons(PORT);

    if (bind(recvfd, (struct sockaddr *)&local, sizeof(local)) < 0)
    {
        perror("bind");
        close(recvfd);
        exit(1);
    }

    sendfd = socket(AF_INET, SOCK_DGRAM, 0);

    if (sendfd < 0)
    {
        perror("socket");
        close(recvfd);
        exit(1);
    }


    if (setsockopt(sendfd, SOL_SOCKET, SO_BROADCAST, &opt, sizeof(opt)) < 0)
    {
        perror("SO_BROADCAST");
        close(recvfd);
        close(sendfd);
        exit(1);
    }

    pthread_t tid;

    if (pthread_create(&tid, NULL, recv_thread, NULL) != 0)
    {
        perror("pthread_create");
        close(recvfd);
        close(sendfd);
        exit(1);
    }

    pthread_detach(tid);

    printf("P2P 程序已启动，监听端口 %d。输入 help 查看命令。\n", PORT);

    char line[BUFSIZE];

    while (1)
    {
        printf("> ");
        fflush(stdout);

        if (fgets(line, sizeof(line), stdin) == NULL)
            break;

        line[strcspn(line, "\r\n")] = '\0';

        if (handle_command(line))
            break;
    }

    close(recvfd);
    close(sendfd);

    printf("程序退出。\n");

    return 0;
}
