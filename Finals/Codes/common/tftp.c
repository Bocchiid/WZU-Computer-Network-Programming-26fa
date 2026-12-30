/** common/tftp.c */

#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <unistd.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "tftp.h"

size_t build_ack(char *buf, uint16_t block)
{
    tftp_ack *a = (tftp_ack *)buf;
    a->opcode = htons(OP_ACK);
    a->block = htons(block);
    return sizeof(tftp_ack);
}

size_t build_error(char *buf, uint16_t code, const char *msg)
{
    uint16_t opcode = htons(OP_ERROR);
    uint16_t error_code = htons(code);
    memcpy(buf, &opcode, 2);
    memcpy(buf + 2, &error_code, 2);
    strcpy(buf + 4, msg);
    return 2 + 2 + strlen(msg) + 1;
}

size_t build_data(char *buf, uint16_t block, const char *data, size_t len)
{
    tftp_data *d = (tftp_data *)buf;
    if (len > TFTP_BLKSIZE)
        len = TFTP_BLKSIZE;
    d->opcode = htons(OP_DATA);
    d->block = htons(block);
    memcpy(d->data, data, len);
    return 4 + len;
}

size_t build_request(char *buf, size_t bufsize, uint16_t opcode,
                     const char *filename, const char *mode)
{
    size_t fn_len = strlen(filename);
    size_t md_len = strlen(mode);
    size_t total = 2 + fn_len + 1 + md_len + 1;
    uint16_t op = htons(opcode);
    if (total > bufsize)
        return 0;
    memcpy(buf, &op, 2);
    memcpy(buf + 2, filename, fn_len + 1);
    memcpy(buf + 2 + fn_len + 1, mode, md_len + 1);
    return total;
}

int parse_request(char *buf, size_t len, char **filename, char **mode)
{
    char *fn;
    char *md;
    size_t fn_len;
    size_t md_len;
    if (len < 4 || buf[len - 1] != '\0')
        return -1;
    fn = buf + 2;
    fn_len = strnlen(fn, len - 2);
    if (fn_len == 0 || fn_len == len - 2)
        return -1;
    md = fn + fn_len + 1;
    md_len = strnlen(md, len - 2 - fn_len - 1);
    if (md_len == 0 || md_len == len - 2 - fn_len - 1)
        return -1;
    *filename = fn;
    *mode = md;
    return 0;
}

int same_peer(const struct sockaddr_in *a, const struct sockaddr_in *b)
{
    return a->sin_family == b->sin_family &&
           a->sin_port == b->sin_port &&
           a->sin_addr.s_addr == b->sin_addr.s_addr;
}

void send_error_pkt(int sock, const struct sockaddr_in *to, socklen_t tolen,
                    uint16_t code, const char *msg)
{
    char buf[TFTP_BLKSIZE];
    size_t n = build_error(buf, code, msg);
    sendto(sock, buf, n, 0, (const struct sockaddr *)to, tolen);
}

void print_tftp_error(const char *buf, ssize_t n)
{
    if (n >= 4)
    {
        printf("[Error] 服务器返回错误 %u: %.*s\n",
               ntohs(*(uint16_t *)(buf + 2)), (int)(n - 4), buf + 4);
        fflush(stdout);
    }
}

void set_timeout(int sock, int sec)
{
    struct timeval tv;
    tv.tv_sec = sec;
    tv.tv_usec = 0;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
}

int wait_ack(int sock, const struct sockaddr_in *serv,
             struct sockaddr_in *peer, socklen_t *peer_len,
             int *locked, uint16_t block, int server_side)
{
    char buf[TFTP_BLKSIZE];
    struct sockaddr_in from;
    socklen_t from_len;
    ssize_t n;
    uint16_t opcode;

    for (;;)
    {
        from_len = sizeof(from);
        n = recvfrom(sock, buf, sizeof(buf), 0,
                     (struct sockaddr *)&from, &from_len);
        if (n < 0)
        {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return WAIT_TIMEOUT;
            perror("recvfrom");
            return WAIT_FAIL;
        }
        if (n < 2)
            continue;
        if (!*locked)
        {
            if (from.sin_addr.s_addr != serv->sin_addr.s_addr)
            {
                send_error_pkt(sock, &from, from_len, ERR_UNKNOWN_TID, "unknown transfer ID");
                continue;
            }
        }
        else if (!same_peer(&from, peer))
        {
            send_error_pkt(sock, &from, from_len, ERR_UNKNOWN_TID, "unknown transfer ID");
            continue;
        }
        opcode = ntohs(*(uint16_t *)buf);
        if (opcode == OP_ERROR)
        {
            if (server_side)
            {
                printf("[Error] client aborted the transfer\n");
                fflush(stdout);
            }
            else
                print_tftp_error(buf, n);
            return WAIT_FAIL;
        }
        if (opcode != OP_ACK || n < (ssize_t)sizeof(tftp_ack))
            continue;
        if (ntohs(((tftp_ack *)buf)->block) != block)
            continue;
        if (!*locked)
        {
            *peer = from;
            *peer_len = from_len;
            *locked = 1;
        }
        return WAIT_OK;
    }
}

int send_data_block(int sock, const struct sockaddr_in *serv,
                    struct sockaddr_in *peer, socklen_t *peer_len,
                    int *locked, uint16_t block,
                    const char *data, size_t len,
                    int server_side, const char *name)
{
    char pkt[4 + TFTP_BLKSIZE];
    size_t pkt_len = build_data(pkt, block, data, len);
    int retry;
    int r;

    for (retry = 0; retry <= TFTP_MAX_RETRY; retry++)
    {
        if (retry > 0)
        {
            printf("[Retry] resend DATA block %u\n", block);
            fflush(stdout);
        }
        if (sendto(sock, pkt, pkt_len, 0,
                   (const struct sockaddr *)peer, *peer_len) < 0)
        {
            perror("sendto");
            return -1;
        }
        r = wait_ack(sock, serv, peer, peer_len, locked, block, server_side);
        if (r == WAIT_OK)
            return 0;
        if (r == WAIT_FAIL)
            return -1;
    }
    if (server_side)
    {
        printf("[Timeout] %s block %u, give up\n", name, block);
        fflush(stdout);
        send_error_pkt(sock, peer, *peer_len, ERR_UNDEFINED, "transfer timeout");
    }
    else
    {
        printf("[Timeout] 文件 %s 第 %u 块发送失败\n", name, block);
        fflush(stdout);
    }
    return -1;
}

void dally_data(int sock, const struct sockaddr_in *peer, socklen_t peer_len,
                uint16_t block)
{
    char buf[4 + TFTP_BLKSIZE];
    char ack[4];
    struct sockaddr_in from;
    socklen_t from_len;
    ssize_t n;
    set_timeout(sock, TFTP_DALLY_SEC);
    for (;;)
    {
        from_len = sizeof(from);
        n = recvfrom(sock, buf, sizeof(buf), 0,
                     (struct sockaddr *)&from, &from_len);
        if (n < 0)
            return;
        if (!same_peer(&from, peer) || n < 4)
            continue;
        if (ntohs(*(uint16_t *)buf) == OP_DATA &&
            ntohs(*(uint16_t *)(buf + 2)) == block)
        {
            build_ack(ack, block);
            sendto(sock, ack, sizeof(tftp_ack), 0,
                   (const struct sockaddr *)peer, peer_len);
        }
    }
}

void trim_line(char *s)
{
    size_t n = strlen(s);
    size_t start = 0;
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' ||
                     s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = '\0';
    while (s[start] == ' ' || s[start] == '\t')
        start++;
    if (start > 0)
        memmove(s, s + start, strlen(s + start) + 1);
}

int read_input(const char *prompt, char *buf, size_t size)
{
    printf("%s", prompt);
    fflush(stdout);
    if (!fgets(buf, (int)size, stdin))
        return -1;
    trim_line(buf);
    return 0;
}

int parse_port(const char *s)
{
    char *end;
    long v;
    errno = 0;
    v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || errno != 0 || v <= 0 || v > 65535)
        return -1;
    return (int)v;
}

int ensure_dir(const char *path)
{
    struct stat st;
    if (stat(path, &st) == 0)
        return S_ISDIR(st.st_mode) ? 0 : -1;
    if (mkdir(path, 0755) == 0 || (errno == EEXIST &&
        stat(path, &st) == 0 && S_ISDIR(st.st_mode)))
        return 0;
    perror("mkdir");
    return -1;
}

int default_dir(char *out, size_t size, const char *sub)
{
    char exe[1024];
    char *slash;
    ssize_t n;
    int len;
    n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0 || (size_t)n >= sizeof(exe))
        return -1;
    exe[n] = '\0';
    slash = strrchr(exe, '/');
    if (!slash)
        return -1;
    *slash = '\0';
    len = snprintf(out, size, "%s/%s", exe, sub);
    if (len < 0 || (size_t)len >= size)
        return -1;
    return 0;
}
