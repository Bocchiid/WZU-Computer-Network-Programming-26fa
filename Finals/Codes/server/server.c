#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <pthread.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "../common/tftp.h"

#define MAX_PATH_LEN 1024
#define MAX_NAME_LEN 256
#define PROGRESS_INTERVAL_MS 1000ULL

typedef struct transfer_task
{
    uint16_t opcode;
    FILE *fp;
    char filename[MAX_NAME_LEN];
    char path[MAX_PATH_LEN];
    char tmp_path[MAX_PATH_LEN];
    struct sockaddr_in client;
    struct in_addr local_ip;
    socklen_t client_len;
} transfer_task;

char root_dir[MAX_PATH_LEN] = ".";
int server_port = TFTP_PORT;

/** Only plain file names are allowed, no path and no '..'. */
int check_filename(const char *name)
{
    if (*name == '\0' || strchr(name, '/') || strchr(name, '\\') ||
        strchr(name, ':') || !strcmp(name, ".") || !strcmp(name, ".."))
        return -1;
    return 0;
}

int build_path(char *out, size_t size, const char *root, const char *name)
{
    int n = snprintf(out, size, "%s/%s", root, name);
    return (n < 0 || (size_t)n >= size) ? -1 : 0;
}

unsigned long long monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000ULL +
           (unsigned long long)ts.tv_nsec / 1000000ULL;
}

void format_amount(char *buf, size_t size, double value)
{
    if (value >= 1024.0 * 1024.0)
        snprintf(buf, size, "%.2f MiB", value / (1024.0 * 1024.0));
    else if (value >= 1024.0)
        snprintf(buf, size, "%.2f KiB", value / 1024.0);
    else
        snprintf(buf, size, "%.0f B", value);
}

/** Print one complete line so progress from concurrent transfers never interleaves. */
void print_progress(uint16_t opcode, const char *filename,
                    unsigned long done, long total)
{
    char done_buf[32];
    format_amount(done_buf, sizeof(done_buf), (double)done);
    if (opcode == OP_RRQ && total >= 0)
    {
        char total_buf[32];
        format_amount(total_buf, sizeof(total_buf), (double)total);
        printf("[Progress] RRQ %s: sent %s / %s\n",
               filename, done_buf, total_buf);
    }
    else
    {
        printf("[Progress] %s %s: %s %s\n",
               opcode == OP_RRQ ? "RRQ" : "WRQ", filename,
               opcode == OP_RRQ ? "sent" : "received", done_buf);
    }
    fflush(stdout);
}

void print_done(uint16_t opcode, const char *filename,
                unsigned long total, unsigned long blocks)
{
    printf("[Done] %s %s completed: %lu bytes, %lu blocks\n",
           opcode == OP_RRQ ? "RRQ" : "WRQ", filename, total, blocks);
    fflush(stdout);
}

int send_file(int sock, const struct sockaddr_in *cli, socklen_t clen,
              FILE *fp, const char *filename)
{
    char data[TFTP_BLKSIZE];
    struct sockaddr_in peer = *cli;
    socklen_t peer_len = clen;
    struct stat st;
    long total_size = -1;
    unsigned long long last_report_ms = monotonic_ms();
    int locked = 1;
    uint16_t block = 1;
    unsigned long total = 0;
    unsigned long blocks = 0;

    if (fstat(fileno(fp), &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0)
        total_size = (long)st.st_size;

    for (;;)
    {
        size_t nread = fread(data, 1, TFTP_BLKSIZE, fp);
        if (ferror(fp))
        {
            perror("fread");
            return -1;
        }
        if (send_data_block(sock, cli, &peer, &peer_len, &locked,
                            block, data, nread, 1, filename) < 0)
            return -1;
        total += nread;
        blocks++;
        if (nread < TFTP_BLKSIZE)
            break;
        {
            unsigned long long now = monotonic_ms();
            if (now - last_report_ms >= PROGRESS_INTERVAL_MS)
            {
                print_progress(OP_RRQ, filename, total, total_size);
                last_report_ms = now;
            }
        }
        block++;
    }
    printf("[Send] %s done, %lu bytes, %lu blocks\n", filename, total, blocks);
    fflush(stdout);
    /** Report the final transferred size after the send summary. */
    print_progress(OP_RRQ, filename, total, total_size);
    print_done(OP_RRQ, filename, total, blocks);
    return 0;
}

int recv_file(int sock, const struct sockaddr_in *cli, socklen_t clen,
              FILE *fp, const char *filename, const char *tmp_path,
              const char *path)
{
    char pkt[4 + TFTP_BLKSIZE + 256];
    char ackpkt[4];
    uint16_t expect = 1;
    uint16_t last_block = 0;
    unsigned long long last_report_ms = monotonic_ms();
    int started = 0;
    int retry = 0;
    int finished = 0;
    unsigned long total = 0;
    unsigned long blocks = 0;

    /** WRQ is acknowledged with block 0. */
    build_ack(ackpkt, last_block);
    if (sendto(sock, ackpkt, sizeof(tftp_ack), 0,
               (const struct sockaddr *)cli, clen) < 0)
    {
        perror("sendto");
        return -1;
    }

    while (!finished)
    {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        ssize_t n = recvfrom(sock, pkt, sizeof(pkt), 0,
                             (struct sockaddr *)&from, &from_len);
        uint16_t opcode;
        uint16_t block;
        size_t len;

        if (n < 0)
        {
            if (errno != EAGAIN && errno != EWOULDBLOCK)
            {
                perror("recvfrom");
                return -1;
            }
            if (++retry > TFTP_MAX_RETRY)
            {
                printf("[Timeout] %s, give up\n", filename);
                fflush(stdout);
                return -1;
            }
            printf("[Retry] resend ACK block %u\n", last_block);
            fflush(stdout);
            if (sendto(sock, ackpkt, sizeof(tftp_ack), 0,
                       (const struct sockaddr *)cli, clen) < 0)
            {
                perror("sendto");
                return -1;
            }
            continue;
        }
        if (!same_peer(&from, cli))
        {
            send_error_pkt(sock, &from, from_len, ERR_UNKNOWN_TID, "unknown transfer ID");
            continue;
        }
        if (n < 4)
            continue;
        opcode = ntohs(*(uint16_t *)pkt);
        if (opcode == OP_ERROR)
        {
            printf("[Error] client aborted the transfer\n");
            fflush(stdout);
            return -1;
        }
        if (opcode != OP_DATA)
            continue;
        block = ntohs(*(uint16_t *)(pkt + 2));
        len = n - 4;
        if (len > TFTP_BLKSIZE)
            continue;

        if (block == expect)
        {
            if (fwrite(pkt + 4, 1, len, fp) != len)
            {
                perror("fwrite");
                send_error_pkt(sock, cli, clen, ERR_DISK_FULL, "write file failed");
                return -1;
            }
            total += len;
            blocks++;
            last_block = block;
            started = 1;
            expect++;
            retry = 0;
            if (len < TFTP_BLKSIZE)
            {
                /** Final ACK is sent after the file is flushed and published. */
                finished = 1;
                break;
            }
            build_ack(ackpkt, block);
            if (sendto(sock, ackpkt, sizeof(tftp_ack), 0,
                       (const struct sockaddr *)cli, clen) < 0)
            {
                perror("sendto");
                return -1;
            }
            {
                unsigned long long now = monotonic_ms();
                if (now - last_report_ms >= PROGRESS_INTERVAL_MS)
                {
                    /** Upload size is unknown until the short final block arrives. */
                    print_progress(OP_WRQ, filename, total, -1);
                    last_report_ms = now;
                }
            }
        }
        else if (started && block == last_block)
        {
            /** Duplicate DATA, including block 0 after 16-bit wrap: ACK again. */
            build_ack(ackpkt, block);
            sendto(sock, ackpkt, sizeof(tftp_ack), 0,
                   (const struct sockaddr *)cli, clen);
        }
    }

    if (fflush(fp) != 0)
    {
        perror("fflush");
        send_error_pkt(sock, cli, clen, ERR_DISK_FULL, "write file failed");
        return -1;
    }

    /**
     * Hard link publishes atomically and fails with EEXIST if another upload
     * created the same name while this transfer was running.
     */
    if (link(tmp_path, path) < 0)
    {
        if (errno == EEXIST)
        {
            printf("[Drop] %s already exists\n", filename);
            fflush(stdout);
            send_error_pkt(sock, cli, clen, ERR_FILE_EXISTS, "file already exists");
        }
        else
        {
            perror("link");
            send_error_pkt(sock, cli, clen, ERR_DISK_FULL, "write file failed");
        }
        return -1;
    }
    unlink(tmp_path);
    build_ack(ackpkt, last_block);
    if (sendto(sock, ackpkt, sizeof(tftp_ack), 0,
               (const struct sockaddr *)cli, clen) < 0)
    {
        perror("sendto");
        return -1;
    }
    printf("[Recv] %s done, %lu bytes, %lu blocks\n", filename, total, blocks);
    fflush(stdout);
    print_progress(OP_WRQ, filename, total, -1);
    print_done(OP_WRQ, filename, total, blocks);
    dally_data(sock, cli, clen, last_block);
    return 0;
}

void finish_task(transfer_task *task, int sock, int ok)
{
    if (task->fp)
        fclose(task->fp);
    if (task->opcode == OP_WRQ && !ok && remove(task->tmp_path) == 0)
    {
        printf("[Drop] incomplete file %s removed\n", task->filename);
        fflush(stdout);
    }
    if (sock >= 0)
        close(sock);
    free(task);
}

void *transfer_thread(void *arg)
{
    transfer_task *task = (transfer_task *)arg;
    struct sockaddr_in local = {0};
    socklen_t local_len = sizeof(local);
    char ip[INET_ADDRSTRLEN];
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    int ok;

    if (sock < 0)
    {
        perror("socket");
        finish_task(task, -1, 0);
        return NULL;
    }

    /** A new socket with an ephemeral port becomes this transfer's TID. */
    local.sin_family = AF_INET;
    local.sin_addr = task->local_ip;
    local.sin_port = 0;
    if (bind(sock, (struct sockaddr *)&local, sizeof(local)) < 0)
    {
        /** Fallback when destination is not a local unicast address. */
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(sock, (struct sockaddr *)&local, sizeof(local)) < 0)
        {
            perror("bind");
            finish_task(task, sock, 0);
            return NULL;
        }
    }
    getsockname(sock, (struct sockaddr *)&local, &local_len);
    set_timeout(sock, TFTP_TIMEOUT_SEC);
    inet_ntop(AF_INET, &task->client.sin_addr, ip, sizeof(ip));
    printf("[Start] %s %s (octet), client %s:%u, server tid %u\n",
           task->opcode == OP_RRQ ? "RRQ" : "WRQ", task->filename,
           ip, ntohs(task->client.sin_port), ntohs(local.sin_port));
    fflush(stdout);

    if (task->opcode == OP_RRQ)
        ok = send_file(sock, &task->client, task->client_len, task->fp, task->filename);
    else
        ok = recv_file(sock, &task->client, task->client_len, task->fp,
                       task->filename, task->tmp_path, task->path);
    finish_task(task, sock, ok == 0);
    return NULL;
}

void handle_request(int sock, struct sockaddr_in *cli, socklen_t clen,
                    char *buf, size_t len, struct in_addr local_ip)
{
    char *filename;
    char *mode;
    char path[MAX_PATH_LEN];
    char tmpl[MAX_PATH_LEN];
    char ip[INET_ADDRSTRLEN];
    uint16_t opcode = ntohs(*(uint16_t *)buf);
    transfer_task *task;
    struct stat st;
    pthread_t tid;
    FILE *fp;
    int fd;

    if (parse_request(buf, len, &filename, &mode) < 0)
    {
        printf("[Drop] bad request\n");
        fflush(stdout);
        send_error_pkt(sock, cli, clen, ERR_ILLEGAL_OP, "bad request");
        return;
    }
    inet_ntop(AF_INET, &cli->sin_addr, ip, sizeof(ip));
    if (strcasecmp(mode, "octet") != 0)
    {
        printf("[Drop] unsupported mode: %s\n", mode);
        fflush(stdout);
        send_error_pkt(sock, cli, clen, ERR_ILLEGAL_OP, "only octet mode supported");
        return;
    }
    if (strlen(filename) >= MAX_NAME_LEN || check_filename(filename) < 0)
    {
        printf("[Drop] illegal filename: %s\n", filename);
        fflush(stdout);
        send_error_pkt(sock, cli, clen, ERR_ACCESS, "illegal filename");
        return;
    }
    if (build_path(path, sizeof(path), root_dir, filename) < 0)
    {
        printf("[Drop] path too long: %s\n", filename);
        fflush(stdout);
        send_error_pkt(sock, cli, clen, ERR_ACCESS, "path too long");
        return;
    }

    if (opcode == OP_RRQ)
    {
        if (stat(path, &st) < 0)
        {
            if (errno == ENOENT)
            {
                printf("[Drop] %s not found for %s:%u\n",
                       filename, ip, ntohs(cli->sin_port));
                fflush(stdout);
                send_error_pkt(sock, cli, clen, ERR_FILE_NOT_FOUND, "file not found");
            }
            else
            {
                perror("stat");
                send_error_pkt(sock, cli, clen, ERR_ACCESS, "cannot open file");
            }
            return;
        }
        if (!S_ISREG(st.st_mode))
        {
            printf("[Drop] %s is not a regular file\n", filename);
            fflush(stdout);
            send_error_pkt(sock, cli, clen, ERR_ACCESS, "not a regular file");
            return;
        }
        fp = fopen(path, "rb");
        if (!fp)
        {
            perror("fopen");
            send_error_pkt(sock, cli, clen, ERR_ACCESS, "cannot open file");
            return;
        }
    }
    else
    {
        if (stat(path, &st) == 0)
        {
            if (!S_ISREG(st.st_mode))
            {
                printf("[Drop] %s is not a regular file\n", filename);
                fflush(stdout);
                send_error_pkt(sock, cli, clen, ERR_ACCESS, "not a regular file");
            }
            else
            {
                /** Project policy (not mandated by RFC 1350): reject an upload whose target already exists. */
                printf("[Drop] %s already exists for %s:%u\n",
                       filename, ip, ntohs(cli->sin_port));
                fflush(stdout);
                send_error_pkt(sock, cli, clen, ERR_FILE_EXISTS, "file already exists");
            }
            return;
        }
        if (errno != ENOENT)
        {
            perror("stat");
            send_error_pkt(sock, cli, clen, ERR_ACCESS, "cannot access file");
            return;
        }
        /** Write to a hidden temp file in the same directory, publish later. */
        int n = snprintf(tmpl, sizeof(tmpl), "%s/.tftp_XXXXXX", root_dir);
        if (n < 0 || (size_t)n >= sizeof(tmpl))
        {
            printf("[Drop] path too long: %s\n", filename);
            fflush(stdout);
            send_error_pkt(sock, cli, clen, ERR_ACCESS, "path too long");
            return;
        }
        fd = mkstemp(tmpl);
        if (fd < 0)
        {
            perror("mkstemp");
            send_error_pkt(sock, cli, clen, ERR_ACCESS, "cannot create file");
            return;
        }
        fchmod(fd, 0644);
        fp = fdopen(fd, "wb");
        if (!fp)
        {
            perror("fdopen");
            close(fd);
            remove(tmpl);
            send_error_pkt(sock, cli, clen, ERR_ACCESS, "cannot create file");
            return;
        }
    }

    task = calloc(1, sizeof(*task));
    if (!task)
    {
        fclose(fp);
        if (opcode == OP_WRQ)
            remove(tmpl);
        send_error_pkt(sock, cli, clen, ERR_UNDEFINED, "server busy");
        return;
    }
    task->opcode = opcode;
    task->fp = fp;
    task->client = *cli;
    task->client_len = clen;
    task->local_ip = local_ip;
    snprintf(task->filename, sizeof(task->filename), "%s", filename);
    snprintf(task->path, sizeof(task->path), "%s", path);
    if (opcode == OP_WRQ)
        snprintf(task->tmp_path, sizeof(task->tmp_path), "%s", tmpl);

    printf("[Accept] %s %s from %s:%u\n",
           opcode == OP_RRQ ? "RRQ" : "WRQ", filename, ip, ntohs(cli->sin_port));
    fflush(stdout);
    if (pthread_create(&tid, NULL, transfer_thread, task) != 0)
    {
        perror("pthread_create");
        finish_task(task, -1, 0);
        send_error_pkt(sock, cli, clen, ERR_UNDEFINED, "server busy");
        return;
    }
    pthread_detach(tid);
}

int open_server_socket(int port)
{
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    int opt = 1;
    struct sockaddr_in addr = {0};
    if (sock < 0)
    {
        perror("socket");
        return -1;
    }
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    setsockopt(sock, IPPROTO_IP, IP_PKTINFO, &opt, sizeof(opt));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0)
    {
        perror("bind");
        close(sock);
        return -1;
    }
    return sock;
}

void print_server_help(void)
{
    printf("可用命令:\n"
           "  help    查看命令列表\n"
           "  status  查看服务器端口和根目录\n"
           "  quit    退出服务器（也可用 exit）\n");
    fflush(stdout);
}

void *console_thread(void *arg)
{
    char line[256];
    (void)arg;
    for (;;)
    {
        if (read_input("tftp-server> ", line, sizeof(line)) < 0)
        {
            printf("\n");
            fflush(stdout);
            return NULL;
        }
        if (line[0] == '\0')
            continue;
        if (strcmp(line, "help") == 0)
            print_server_help();
        else if (strcmp(line, "status") == 0)
        {
            printf("端口: %d, 根目录: %s\n", server_port, root_dir);
            fflush(stdout);
        }
        else if (strcmp(line, "quit") == 0 || strcmp(line, "exit") == 0)
        {
            printf("服务器已退出。\n");
            fflush(stdout);
            exit(0);
        }
        else
        {
            printf("未知命令: %s（输入 help 查看可用命令）\n", line);
            fflush(stdout);
        }
    }
}

void print_server_usage(const char *prog)
{
    printf("用法: %s                     进入交互模式\n", prog);
    printf("      %s <端口> [根目录]\n", prog);
    printf("      端口默认 69（小于 1024 需 root），根目录默认 server/files。\n");
    fflush(stdout);
}

int main(int argc, char *argv[])
{
    int interactive = (argc == 1);
    int port = TFTP_PORT;
    int sock = -1;
    struct stat st;
    char default_root[MAX_PATH_LEN];

    if (default_dir(default_root, sizeof(default_root), "server/files") < 0)
        snprintf(default_root, sizeof(default_root), "server/files");

    if (interactive)
    {
        char line[MAX_PATH_LEN];
        char prompt[MAX_PATH_LEN + 128];
        printf("=== TFTP 服务器 ===\n");
        printf("提示: 方括号内为默认值，直接回车使用默认值。\n");
        fflush(stdout);

        for (;;)
        {
            if (read_input("> 请输入 TFTP 服务器端口 [默认 69]: ", line, sizeof(line)) < 0)
            {
                printf("\n");
                fflush(stdout);
                return 0;
            }
            port = line[0] == '\0' ? TFTP_PORT : parse_port(line);
            if (port < 0)
            {
                printf("无效的端口号（范围 1-65535）。\n");
                fflush(stdout);
                continue;
            }
            if (port < 1024 && geteuid() != 0)
            {
                printf("端口 %d 需要 root 权限：请使用 sudo 运行，或改用 1024 以上端口（如 6969）。\n", port);
                fflush(stdout);
                continue;
            }
            sock = open_server_socket(port);
            if (sock >= 0)
                break;
            printf("端口 %d 绑定失败，请换一个端口重试。\n", port);
            fflush(stdout);
        }

        for (;;)
        {
            snprintf(prompt, sizeof(prompt), "> 请输入根目录 [默认 %s]: ", default_root);
            if (read_input(prompt, line, sizeof(line)) < 0)
            {
                printf("\n");
                fflush(stdout);
                close(sock);
                return 0;
            }
            if (line[0] == '\0')
            {
                if (ensure_dir(default_root) < 0)
                {
                    printf("默认根目录无法创建: %s\n", default_root);
                    fflush(stdout);
                    continue;
                }
                snprintf(root_dir, sizeof(root_dir), "%s", default_root);
            }
            else
            {
                int n = snprintf(root_dir, sizeof(root_dir), "%s", line);
                if (n < 0 || (size_t)n >= sizeof(root_dir))
                {
                    printf("根目录路径过长。\n");
                    fflush(stdout);
                    continue;
                }
            }
            if (stat(root_dir, &st) == 0 && S_ISDIR(st.st_mode))
                break;
            printf("根目录不存在或不是目录: %s\n", root_dir);
            fflush(stdout);
        }
    }
    else
    {
        if (argc > 3)
        {
            print_server_usage(argv[0]);
            return 1;
        }
        port = parse_port(argv[1]);
        if (port < 0)
        {
            print_server_usage(argv[0]);
            return 1;
        }
        if (argc >= 3)
        {
            int n = snprintf(root_dir, sizeof(root_dir), "%s", argv[2]);
            if (n < 0 || (size_t)n >= sizeof(root_dir))
            {
                printf("根目录路径过长。\n");
                fflush(stdout);
                return 1;
            }
        }
        else
        {
            if (ensure_dir(default_root) < 0)
                return 1;
            snprintf(root_dir, sizeof(root_dir), "%s", default_root);
        }
        if (stat(root_dir, &st) < 0 || !S_ISDIR(st.st_mode))
        {
            printf("根目录不存在: %s\n", root_dir);
            fflush(stdout);
            return 1;
        }
        sock = open_server_socket(port);
        if (sock < 0)
            return 1;
    }

    server_port = port;
    printf("server listening on udp %d, root %s\n", port, root_dir);
    fflush(stdout);
    if (interactive)
    {
        pthread_t ctid;
        printf("输入 help 查看可用命令。\n");
        fflush(stdout);
        if (pthread_create(&ctid, NULL, console_thread, NULL) == 0)
            pthread_detach(ctid);
        else
            perror("pthread_create");
    }

    while (1)
    {
        char buf[4 + TFTP_BLKSIZE + 256];
        char cbuf[256] __attribute__((aligned(8)));
        struct sockaddr_in cli;
        struct iovec iov = {buf, sizeof(buf)};
        struct msghdr msg = {0};
        struct in_addr local_ip = {0};
        struct cmsghdr *cmsg;
        uint16_t opcode;
        ssize_t n;

        msg.msg_name = &cli;
        msg.msg_namelen = sizeof(cli);
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = cbuf;
        msg.msg_controllen = sizeof(cbuf);
        n = recvmsg(sock, &msg, 0);
        if (n < 0)
        {
            if (errno == EINTR)
                continue;
            perror("recvmsg");
            break;
        }
        for (cmsg = CMSG_FIRSTHDR(&msg); cmsg; cmsg = CMSG_NXTHDR(&msg, cmsg))
        {
            if (cmsg->cmsg_level == IPPROTO_IP && cmsg->cmsg_type == IP_PKTINFO)
            {
                struct in_pktinfo *pi = (struct in_pktinfo *)CMSG_DATA(cmsg);
                local_ip = pi->ipi_addr;
            }
        }
        if (n < 2)
            continue;
        opcode = ntohs(*(uint16_t *)buf);
        printf("[Recv] opcode=%u from %s:%u len=%zd\n",
               opcode, inet_ntoa(cli.sin_addr), ntohs(cli.sin_port), n);
        fflush(stdout);
        if (opcode == OP_RRQ || opcode == OP_WRQ)
            handle_request(sock, &cli, msg.msg_namelen, buf, (size_t)n, local_ip);
        else if (opcode == OP_ERROR)
        {
            /** Ignore error packages, otherwise two sides may loop forever. */
        }
        else
            send_error_pkt(sock, &cli, msg.msg_namelen, ERR_ILLEGAL_OP,
                           "illegal TFTP operation");
    }
    close(sock);
    return 0;
}
