#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <unistd.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "../common/tftp.h"

#define MAX_PATH_LEN 1024

char downloads_dir[MAX_PATH_LEN] = "downloads";

int do_get(int sock, struct sockaddr_in *serv, const char *remote,
           const char *local)
{
    char req[MAX_PATH_LEN];
    char pkt[4 + TFTP_BLKSIZE + 256];
    char tmp[MAX_PATH_LEN];
    struct sockaddr_in peer = {0};
    socklen_t peer_len = sizeof(peer);
    uint16_t expect = 1;
    uint16_t last_ack = 0;
    int locked = 0;
    int started = 0;
    int retry = 0;
    int finished = 0;
    unsigned long total = 0;
    unsigned long blocks = 0;
    struct stat st;
    FILE *fp;
    size_t req_len;
    int n;

    req_len = build_request(req, sizeof(req), OP_RRQ, remote, "octet");
    if (req_len == 0)
    {
        printf("文件名过长。\n");
        fflush(stdout);
        return -1;
    }

    /** Write a .part file first, rename it only when the whole file arrives. */
    n = snprintf(tmp, sizeof(tmp), "%s.part", local);
    if (n < 0 || (size_t)n >= sizeof(tmp))
    {
        printf("本地文件名过长。\n");
        fflush(stdout);
        return -1;
    }

    /** Local file policy (not part of TFTP): ask before overwriting. */
    if (stat(local, &st) == 0)
    {
        char answer[64];
        if (S_ISDIR(st.st_mode))
        {
            printf("本地路径 %s 是目录，无法覆盖。\n", local);
            fflush(stdout);
            return -1;
        }
        printf("本地文件 %s 已存在，是否覆盖? (y/N): ", local);
        fflush(stdout);
        if (!fgets(answer, sizeof(answer), stdin) ||
            (answer[0] != 'y' && answer[0] != 'Y'))
        {
            printf("已取消下载。\n");
            fflush(stdout);
            return -1;
        }
    }

    fp = fopen(tmp, "wb");
    if (!fp)
    {
        perror("fopen");
        return -1;
    }

    while (!finished)
    {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        ssize_t r;
        uint16_t opcode;
        uint16_t block;
        size_t len;

        /** The first RRQ is sent before the server's TID is known. */
        if (!locked && sendto(sock, req, req_len, 0,
                              (const struct sockaddr *)serv, sizeof(*serv)) < 0)
        {
            perror("sendto");
            break;
        }
        r = recvfrom(sock, pkt, sizeof(pkt), 0,
                     (struct sockaddr *)&from, &from_len);
        if (r < 0)
        {
            if (errno != EAGAIN && errno != EWOULDBLOCK)
            {
                perror("recvfrom");
                break;
            }
            if (++retry > TFTP_MAX_RETRY)
            {
                printf("[Timeout] 等待服务器响应失败\n");
                fflush(stdout);
                break;
            }
            if (locked)
            {
                char ack[4];
                printf("[Retry] resend ACK block %u\n", last_ack);
                fflush(stdout);
                build_ack(ack, last_ack);
                sendto(sock, ack, sizeof(tftp_ack), 0,
                       (const struct sockaddr *)&peer, peer_len);
            }
            else
            {
                printf("[Retry] resend RRQ\n");
                fflush(stdout);
            }
            continue;
        }
        if (r < 2)
            continue;
        if (!locked)
        {
            if (from.sin_addr.s_addr != serv->sin_addr.s_addr)
            {
                send_error_pkt(sock, &from, from_len, ERR_UNKNOWN_TID, "unknown transfer ID");
                continue;
            }
        }
        else if (!same_peer(&from, &peer))
        {
            send_error_pkt(sock, &from, from_len, ERR_UNKNOWN_TID, "unknown transfer ID");
            continue;
        }
        opcode = ntohs(*(uint16_t *)pkt);
        if (opcode == OP_ERROR)
        {
            print_tftp_error(pkt, r);
            break;
        }
        if (opcode != OP_DATA || r < 4)
            continue;
        block = ntohs(*(uint16_t *)(pkt + 2));
        len = r - 4;
        if (len > TFTP_BLKSIZE)
            continue;
        if (!locked)
        {
            /** The first DATA learns the server's transfer ID. */
            if (block != expect)
                continue;
            peer = from;
            peer_len = from_len;
            locked = 1;
        }

        if (block == expect)
        {
            char ack[4];
            if (fwrite(pkt + 4, 1, len, fp) != len)
            {
                perror("fwrite");
                send_error_pkt(sock, &peer, peer_len, ERR_DISK_FULL, "write file failed");
                break;
            }
            total += len;
            blocks++;
            last_ack = block;
            started = 1;
            expect++;
            retry = 0;
            build_ack(ack, block);
            if (sendto(sock, ack, sizeof(tftp_ack), 0,
                       (const struct sockaddr *)&peer, peer_len) < 0)
            {
                perror("sendto");
                break;
            }
            if (len < TFTP_BLKSIZE)
            {
                finished = 1;
                break;
            }
        }
        else if (started && block == last_ack)
        {
            /** Duplicate DATA, including block 0 after 16-bit wrap: ACK again. */
            char ack[4];
            build_ack(ack, block);
            sendto(sock, ack, sizeof(tftp_ack), 0,
                   (const struct sockaddr *)&peer, peer_len);
        }
    }

    fclose(fp);
    if (!finished)
    {
        remove(tmp);
        printf("[Drop] %s transfer failed, temporary file removed\n", local);
        fflush(stdout);
        return -1;
    }
    if (rename(tmp, local) < 0)
    {
        perror("rename");
        remove(tmp);
        return -1;
    }
    printf("[Get] %s done, %lu bytes, %lu blocks\n", local, total, blocks);
    fflush(stdout);
    dally_data(sock, &peer, peer_len, last_ack);
    return 0;
}

int do_put(int sock, struct sockaddr_in *serv, const char *local,
           const char *remote)
{
    char req[MAX_PATH_LEN];
    char data[TFTP_BLKSIZE];
    struct sockaddr_in peer = {0};
    socklen_t peer_len = sizeof(peer);
    uint16_t block = 1;
    int locked = 0;
    int retry;
    unsigned long total = 0;
    unsigned long blocks = 0;
    FILE *fp;
    size_t req_len;

    fp = fopen(local, "rb");
    if (!fp)
    {
        perror("fopen");
        return -1;
    }
    req_len = build_request(req, sizeof(req), OP_WRQ, remote, "octet");
    if (req_len == 0)
    {
        printf("文件名过长。\n");
        fflush(stdout);
        fclose(fp);
        return -1;
    }

    /** WRQ must be acknowledged with block 0 before the first DATA. */
    for (retry = 0; retry <= TFTP_MAX_RETRY; retry++)
    {
        int r;
        if (retry > 0)
        {
            printf("[Retry] resend WRQ\n");
            fflush(stdout);
        }
        if (sendto(sock, req, req_len, 0,
                   (const struct sockaddr *)serv, sizeof(*serv)) < 0)
        {
            perror("sendto");
            fclose(fp);
            return -1;
        }
        r = wait_ack(sock, serv, &peer, &peer_len, &locked, 0, 0);
        if (r == WAIT_OK)
            break;
        if (r == WAIT_FAIL)
        {
            fclose(fp);
            return -1;
        }
    }
    if (retry > TFTP_MAX_RETRY)
    {
        printf("[Timeout] 服务器没有响应 WRQ\n");
        fflush(stdout);
        fclose(fp);
        return -1;
    }

    for (;;)
    {
        size_t nread = fread(data, 1, TFTP_BLKSIZE, fp);
        if (ferror(fp))
        {
            perror("fread");
            fclose(fp);
            return -1;
        }
        if (send_data_block(sock, serv, &peer, &peer_len, &locked,
                            block, data, nread, 0, local) < 0)
        {
            fclose(fp);
            return -1;
        }
        total += nread;
        blocks++;
        if (nread < TFTP_BLKSIZE)
            break;
        block++;
    }
    fclose(fp);
    printf("[Put] %s done, %lu bytes, %lu blocks\n", local, total, blocks);
    fflush(stdout);
    return 0;
}

/** Do one get/put on a fresh UDP socket. Return 0 on success, nonzero on fail. */
int run_transfer(const char *host, int port, const char *cmd,
                 const char *file, const char *name)
{
    char local[MAX_PATH_LEN];
    struct sockaddr_in servaddr = {0};
    struct in_addr addr;
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    int ret;
    int n;

    if (sock < 0)
    {
        perror("socket");
        return -1;
    }
    if (inet_pton(AF_INET, host, &addr) != 1)
    {
        printf("无效的服务器 IP 地址: %s\n", host);
        fflush(stdout);
        close(sock);
        return -1;
    }
    servaddr.sin_family = AF_INET;
    servaddr.sin_addr = addr;
    servaddr.sin_port = htons(port);
    set_timeout(sock, TFTP_TIMEOUT_SEC);

    if (strcmp(cmd, "get") == 0)
    {
        const char *lname = name ? name : file;
        if (strchr(lname, '/'))
            n = snprintf(local, sizeof(local), "%s", lname);
        else
            n = snprintf(local, sizeof(local), "%s/%s", downloads_dir, lname);
        if (n < 0 || (size_t)n >= sizeof(local))
        {
            printf("本地文件名过长。\n");
            fflush(stdout);
            close(sock);
            return -1;
        }
        printf("[Get] %s:%d %s -> %s (octet)\n", host, port, file, local);
        fflush(stdout);
        ret = do_get(sock, &servaddr, file, local);
    }
    else
    {
        const char *slash = strrchr(file, '/');
        const char *rname = name ? name : (slash ? slash + 1 : file);
        printf("[Put] %s -> %s:%d %s (octet)\n", file, host, port, rname);
        fflush(stdout);
        ret = do_put(sock, &servaddr, file, rname);
    }
    close(sock);
    if (ret == 0)
        printf("传输完成。\n");
    else
        printf("传输失败。\n");
    fflush(stdout);
    return ret;
}

void print_client_help(void)
{
    printf("可用命令:\n"
           "  help                          查看命令列表\n"
           "  get <远程文件> [本地文件]     下载到 client/downloads（省略本地文件名时同名）\n"
           "  put <本地文件> [远程文件]     上传到服务器 files 目录（省略远程文件名时取本地文件名）\n"
           "  status                        查看当前服务器和下载目录\n"
           "  quit / exit                   退出客户端\n"
           "说明: 传输模式固定为 octet；本地文件名含 / 时按该路径保存。\n");
    fflush(stdout);
}

int split_args(char *line, char **args, int max)
{
    int n = 0;
    char *p = strtok(line, " \t");
    while (p && n < max)
    {
        args[n++] = p;
        p = strtok(NULL, " \t");
    }
    return n;
}

int interactive_client(void)
{
    char line[MAX_PATH_LEN];
    char host[INET_ADDRSTRLEN];
    int port = TFTP_PORT;

    printf("=== TFTP 客户端 ===\n");
    printf("提示: 方括号内为默认值，直接回车使用默认值。\n");
    fflush(stdout);

    for (;;)
    {
        struct in_addr addr;
        const char *input;
        if (read_input("> 请输入服务器 IP [默认 127.0.0.1]: ", line, sizeof(line)) < 0)
        {
            printf("\n");
            fflush(stdout);
            return 0;
        }
        input = line[0] == '\0' ? "127.0.0.1" : line;
        if (inet_pton(AF_INET, input, &addr) == 1)
        {
            inet_ntop(AF_INET, &addr, host, sizeof(host));
            break;
        }
        printf("无效的服务器 IP 地址: %s，请重新输入。\n", input);
        fflush(stdout);
    }

    for (;;)
    {
        if (read_input("> 请输入服务器端口 [默认 69]: ", line, sizeof(line)) < 0)
        {
            printf("\n");
            fflush(stdout);
            return 0;
        }
        if (line[0] == '\0')
        {
            port = TFTP_PORT;
            break;
        }
        port = parse_port(line);
        if (port > 0)
            break;
        printf("无效的端口号: %s（范围 1-65535）。\n", line);
        fflush(stdout);
    }
    printf("当前服务器: %s:%d，下载目录: %s，输入 help 查看命令。\n",
           host, port, downloads_dir);
    fflush(stdout);

    for (;;)
    {
        char *tokens[8];
        int nt;
        if (read_input("tftp> ", line, sizeof(line)) < 0)
        {
            printf("\n");
            fflush(stdout);
            break;
        }
        nt = split_args(line, tokens, 8);
        if (nt == 0)
            continue;
        if (strcmp(tokens[0], "help") == 0)
            print_client_help();
        else if (strcmp(tokens[0], "status") == 0)
        {
            printf("当前服务器: %s:%d\n下载目录: %s\n", host, port, downloads_dir);
            fflush(stdout);
        }
        else if (strcmp(tokens[0], "quit") == 0 || strcmp(tokens[0], "exit") == 0)
        {
            printf("已退出。\n");
            fflush(stdout);
            break;
        }
        else if (strcmp(tokens[0], "get") == 0 || strcmp(tokens[0], "put") == 0)
        {
            const char *cmd = tokens[0];
            if (nt < 2 || nt > 3)
            {
                printf("用法: %s <%s文件> [%s文件]\n", cmd,
                       strcmp(cmd, "get") == 0 ? "远程" : "本地",
                       strcmp(cmd, "get") == 0 ? "本地" : "远程");
                fflush(stdout);
                continue;
            }
            run_transfer(host, port, cmd, tokens[1], nt == 3 ? tokens[2] : NULL);
        }
        else
        {
            printf("未知命令: %s（输入 help 查看可用命令）\n", tokens[0]);
            fflush(stdout);
        }
    }
    return 0;
}

void print_usage(const char *prog)
{
    printf("用法: %s                     进入交互模式\n", prog);
    printf("      %s <服务器IP> <端口> get <远程文件> [本地文件]\n", prog);
    printf("      %s <服务器IP> <端口> put <本地文件> [远程文件]\n", prog);
    printf("      模式固定为 octet；get 默认保存到 client/downloads/。\n");
    printf("      例:   %s 127.0.0.1 6969 get welcome.txt\n", prog);
    fflush(stdout);
}

int main(int argc, char *argv[])
{
    char default_dl[MAX_PATH_LEN];
    const char *host;
    const char *cmd;
    const char *name = NULL;
    struct in_addr addr;
    int port;

    if (default_dir(default_dl, sizeof(default_dl), "client/downloads") < 0)
        snprintf(default_dl, sizeof(default_dl), "client/downloads");
    if (ensure_dir(default_dl) < 0)
        return 1;
    snprintf(downloads_dir, sizeof(downloads_dir), "%s", default_dl);

    if (argc == 1)
        return interactive_client();
    if (argc != 5 && argc != 6)
    {
        print_usage(argv[0]);
        return 1;
    }
    host = argv[1];
    port = parse_port(argv[2]);
    cmd = argv[3];
    if (port < 0)
    {
        printf("无效的端口号: %s\n", argv[2]);
        fflush(stdout);
        return 1;
    }
    if (strcmp(cmd, "get") != 0 && strcmp(cmd, "put") != 0)
    {
        print_usage(argv[0]);
        return 1;
    }
    if (inet_pton(AF_INET, host, &addr) != 1)
    {
        printf("无效的服务器 IP 地址: %s\n", host);
        fflush(stdout);
        return 1;
    }
    if (argc == 6)
        name = argv[5];
    return run_transfer(host, port, cmd, argv[4], name) == 0 ? 0 : 1;
}
