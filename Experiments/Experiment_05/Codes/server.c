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
#include <sys/stat.h>
#include <pthread.h>

#define PORT 8888
#define BUFSIZE 4096

typedef struct file_request
{
    uint8_t cmd;
    uint32_t name_len;
    uint64_t file_size;
    uint64_t offset;
} __attribute__((packed)) file_request;

void *handler(void *arg)
{
    int connfd = *(int *)arg;

    free(arg);

    file_request req;

    if (recv(connfd, &req, sizeof(req), 0) <= 0)
    {
        perror("recv file request");
        close(connfd);
        return NULL;
    }

    req.name_len = ntohl(req.name_len);
    req.file_size = be64toh(req.file_size);
    req.offset = be64toh(req.offset);

    char file_name[256] = {0};

    if (req.name_len >= sizeof(file_name))
        req.name_len = sizeof(file_name) - 1;

    if (recv(connfd, file_name, req.name_len, 0) <= 0)
    {
        perror("recv file name");
        close(connfd);
        return NULL;
    }

    file_name[req.name_len] = '\0';

    struct sockaddr_in cliaddr;
    socklen_t clilen = sizeof(cliaddr);

    getpeername(connfd, (struct sockaddr *)&cliaddr, &clilen);

    char cli_ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &cliaddr.sin_addr, cli_ip, sizeof(cli_ip));
    int cli_port = ntohs(cliaddr.sin_port);

    int fd = open(file_name, O_RDONLY);
    struct stat st;

    if (fd < 0 || fstat(fd, &st) < 0)
    {
        perror("file");

        if (fd >= 0)
            close(fd);

        int64_t error_len = -1;
        uint64_t error_len_net = htobe64((uint64_t)error_len);

        send(connfd, &error_len_net, sizeof(error_len_net), 0);

        close(connfd);
        return NULL;
    }

    uint64_t file_size = st.st_size;

    if (req.offset > file_size)
    {
        int64_t error_len = -2;
        uint64_t error_len_net = htobe64((uint64_t)error_len);

        send(connfd, &error_len_net, sizeof(error_len_net), 0);

        close(fd);
        close(connfd);
        return NULL;
    }

    printf("[Start] Client %s:%d downloads %s, file size = %llu bytes.\n",
           cli_ip, cli_port, file_name, (unsigned long long)file_size);

    uint64_t file_size_net = htobe64(file_size);

    if (send(connfd, &file_size_net, sizeof(file_size_net), 0) <= 0)
    {
        close(fd);
        close(connfd);
        return NULL;
    }

    if (lseek(fd, req.offset, SEEK_SET) < 0)
    {
        perror("lseek error");
        close(fd);
        close(connfd);
        return NULL;
    }

    char buf[BUFSIZE];
    ssize_t n;
    uint64_t sent = 0;

    while ((n = read(fd, buf, sizeof(buf))) > 0)
    {
        ssize_t off = 0;

        while (off < n)
        {
            ssize_t s = send(connfd, buf + off, n - off, 0);

            if (s <= 0)
            {
                printf("[Failed] Client %s:%d downloads %s, %llu bytes sent.\n",
                       cli_ip, cli_port, file_name, (unsigned long long)sent);

                close(fd);
                close(connfd);
                return NULL;
            }

            off += s;
        }

        sent += n;
    }

    printf("[File] Client %s:%d downloaded %s successfully, %llu bytes sent.\n",
           cli_ip, cli_port, file_name, (unsigned long long)sent);

    close(fd);
    close(connfd);

    return NULL;
}

int main()
{
    int listenfd = socket(AF_INET, SOCK_STREAM, 0);

    if (listenfd < 0)
    {
        perror("socket");
        exit(1);
    }

    int opt = 1;
    setsockopt(listenfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in servaddr = {0};
    servaddr.sin_family = AF_INET;
    servaddr.sin_addr.s_addr = htonl(INADDR_ANY);
    servaddr.sin_port = htons(PORT);

    if (bind(listenfd, (struct sockaddr *)&servaddr, sizeof(servaddr)) < 0)
    {
        perror("bind");
        close(listenfd);
        exit(1);
    }

    if (listen(listenfd, 10) < 0)
    {
        perror("listen");
        close(listenfd);
        exit(1);
    }

    printf("Server is listening on port 8888 and waiting for client.\n");

    while (1)
    {
        int *connfd = malloc(sizeof(int));

        *connfd = accept(listenfd, NULL, NULL);

        if (*connfd < 0)
        {
            perror("accept");
            continue;
        }

        pthread_t tid;

        pthread_create(&tid, NULL, handler, connfd);
        pthread_detach(tid);
    }

    close(listenfd);

    return 0;
}
