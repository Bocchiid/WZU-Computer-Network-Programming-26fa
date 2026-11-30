#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <string.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <endian.h>

#define PORT 8888
#define BUFSIZE 4096

typedef struct file_request
{
    uint8_t cmd;
    uint32_t name_len;
    uint64_t file_size;
    uint64_t offset;
} __attribute__((packed)) file_request;

int recv_all(int fd, void *buf, size_t len)
{
    size_t done = 0;

    while (done < len)
    {
        ssize_t n = recv(fd, (char *)buf + done, len - done, 0);

        if (n <= 0)
            return -1;

        done += n;
    }

    return 0;
}

int send_all(int fd, const void *buf, size_t len)
{
    size_t done = 0;

    while (done < len)
    {
        ssize_t n = send(fd, (const char *)buf + done, len - done, 0);

        if (n <= 0)
            return -1;

        done += n;
    }

    return 0;
}

int main(int argc, char *argv[])
{
    if (argc < 4)
    {
        printf("用法: %s <服务器IP> <服务器文件名> <本地保存文件名> [断点偏移量]\n", argv[0]);
        return 1;
    }

    char *server_ip = argv[1];
    char *remote_file = argv[2];
    char *local_file = argv[3];

    uint64_t offset = 0;

    if (argc >= 5)
    {
        offset = strtoull(argv[4], NULL, 10);
    }

    int sockfd = socket(AF_INET, SOCK_STREAM, 0);

    if (sockfd < 0)
    {
        perror("socket");
        exit(1);
    }

    struct sockaddr_in servaddr = {0};
    servaddr.sin_family = AF_INET;
    servaddr.sin_port = htons(PORT);

    if (inet_pton(AF_INET, server_ip, &servaddr.sin_addr) <= 0)
    {
        printf("无效的服务器 IP 地址: %s\n", server_ip);
        close(sockfd);
        exit(1);
    }

    if (connect(sockfd, (struct sockaddr *)&servaddr, sizeof(servaddr)) < 0)
    {
        perror("connect");
        close(sockfd);
        exit(1);
    }

    printf("已连接到服务器 %s:%d\n", server_ip, PORT);

    file_request req = {0};
    req.cmd = 'D';
    req.name_len = htonl(strlen(remote_file));
    req.file_size = htobe64(0);
    req.offset = htobe64(offset);

    if (send_all(sockfd, &req, sizeof(req)) < 0)
    {
        perror("send req");
        close(sockfd);
        exit(1);
    }

    if (send_all(sockfd, remote_file, strlen(remote_file)) < 0)
    {
        perror("send file name");
        close(sockfd);
        exit(1);
    }

    uint64_t file_size_net;

    if (recv_all(sockfd, &file_size_net, sizeof(file_size_net)) < 0)
    {
        perror("recv file size");
        close(sockfd);
        exit(1);
    }

    int64_t file_size = (int64_t)be64toh(file_size_net);

    if (file_size < 0)
    {
        printf("服务器返回错误码: %lld\n", (long long)file_size);
        close(sockfd);
        return 1;
    }

    int fd = open(local_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);

    if (fd < 0)
    {
        perror("open local file");
        close(sockfd);
        exit(1);
    }

    printf("服务器文件大小: %lld 字节，开始接收\n", (long long)file_size);

    if (offset > 0 && lseek(fd, offset, SEEK_SET) < 0)
    {
        perror("lseek error");
        close(fd);
        close(sockfd);
        exit(1);
    }

    uint64_t total = (uint64_t)file_size - offset;
    uint64_t received = 0;
    char buf[BUFSIZE];

    while (received < total)
    {
        size_t want = total - received > BUFSIZE ? BUFSIZE : total - received;
        ssize_t n = recv(sockfd, buf, want, 0);

        if (n <= 0)
            break;

        ssize_t off = 0;

        while (off < n)
        {
            ssize_t w = write(fd, buf + off, n - off);

            if (w <= 0)
            {
                perror("write local file");
                close(fd);
                close(sockfd);
                exit(1);
            }

            off += w;
        }

        received += n;

        if (received / (1024 * 1024) != (received - n) / (1024 * 1024))
        {
            printf("\r已接收 %llu / %llu 字节", (unsigned long long)received,
                   (unsigned long long)total);
            fflush(stdout);
        }
    }

    close(fd);
    close(sockfd);

    if (received == total)
    {
        printf("\n[File] %s downloaded successfully, %llu bytes received.\n",
               local_file, (unsigned long long)received);
        return 0;
    }

    printf("\n[Failed] %s downloaded failed, %llu bytes received.\n",
           local_file, (unsigned long long)received);

    return 1;
}
