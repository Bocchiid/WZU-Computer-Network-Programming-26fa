#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <string.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <arpa/inet.h>

#define PORT 8888
#define BUFSIZE 256

int main(int argc, char *argv[])
{
    if (argc < 2)
    {
        printf("用法: %s <服务器IP>\n", argv[0]);
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);

    int sockfd = socket(AF_INET, SOCK_STREAM, 0);

    if (sockfd < 0)
    {
        perror("socket");
        exit(1);
    }

    struct sockaddr_in servaddr = {0};
    servaddr.sin_family = AF_INET;
    servaddr.sin_port = htons(PORT);

    if (inet_pton(AF_INET, argv[1], &servaddr.sin_addr) <= 0)
    {
        printf("无效的服务器 IP 地址: %s\n", argv[1]);
        close(sockfd);
        exit(1);
    }

    if (connect(sockfd, (struct sockaddr *)&servaddr, sizeof(servaddr)) < 0)
    {
        perror("connect");
        close(sockfd);
        exit(1);
    }

    printf("已连接到服务器 %s:%d\n", argv[1], PORT);

    char buf[BUFSIZE];
    ssize_t n = recv(sockfd, buf, sizeof(buf) - 1, 0);

    if (n > 0)
    {
        buf[n] = '\0';
        printf("服务器消息: %s\n", buf);
    }

    char msg[BUFSIZE];

    printf("请输入要发送的消息: ");
    fflush(stdout);

    if (fgets(msg, sizeof(msg), stdin) == NULL)
    {
        close(sockfd);
        return 1;
    }

    msg[strcspn(msg, "\r\n")] = '\0';

    send(sockfd, msg, strlen(msg), 0);
    printf("已发送: %s\n", msg);

    while ((n = recv(sockfd, buf, sizeof(buf) - 1, 0)) > 0)
    {
        buf[n] = '\0';
        printf("服务器消息: %s\n", buf);
    }

    printf("服务器已关闭连接。\n");

    close(sockfd);

    return 0;
}
