#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <string.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define PORT 8888
#define BUFSIZE 1024

int main(int argc, char *argv[])
{
    if (argc < 2)
    {
        printf("用法: %s <服务器IP> [bad]\n", argv[0]);
        return 1;
    }

    int sockfd = socket(AF_INET, SOCK_DGRAM, 0);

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

    printf("已连接到服务器 %s:%d\n", argv[1], PORT);


    if (argc >= 3 && !strcmp(argv[2], "bad"))
    {
        char bad[] = "bad message";

        sendto(sockfd, bad, sizeof(bad) - 1, 0,
               (struct sockaddr *)&servaddr, sizeof(servaddr));

        printf("已发送一条不带结尾 '\\0' 的报文: %s\n", bad);
        close(sockfd);
        return 0;
    }

    printf("输入消息后回车，服务器会原样发回，输入 bye 退出。\n");

    char line[BUFSIZE];
    char buf[BUFSIZE];

    while (1)
    {
        printf("> ");
        fflush(stdout);

        if (fgets(line, sizeof(line), stdin) == NULL)
            break;


        line[strcspn(line, "\r\n")] = '\0';


        int len = strlen(line) + 1;

        if (sendto(sockfd, line, len, 0,
                   (struct sockaddr *)&servaddr, sizeof(servaddr)) < 0)
        {
            perror("sendto");
            break;
        }

        printf("已发送: %s\n", line);

        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);

        int n = recvfrom(sockfd, buf, sizeof(buf) - 1, 0,
                         (struct sockaddr *)&from, &fromlen);

        if (n < 0)
        {
            perror("recvfrom");
            break;
        }


        buf[n] = '\0';

        printf("服务器回显: %s\n", buf);

        if (!strcmp(line, "bye"))
            break;
    }

    close(sockfd);

    return 0;
}
