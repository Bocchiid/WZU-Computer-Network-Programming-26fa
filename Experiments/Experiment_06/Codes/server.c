#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <string.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <pthread.h>

#define PORT 8888
#define BUFSIZE 256
#define MAX_CLIENTS 10

volatile sig_atomic_t stop = 0;

int set_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);

    if (flags < 0)
        return -1;

    flags |= O_NONBLOCK;

    return fcntl(fd, F_SETFL, flags);
}

void *command_handler(void *arg)
{
    (void)arg;

    char cmd[64];

    while (fgets(cmd, sizeof(cmd), stdin))
    {
        cmd[strcspn(cmd, "\r\n")] = '\0';

        if (!strcmp(cmd, "bye"))
        {
            stop = 1;
            break;
        }
    }

    return NULL;
}

int main()
{
    signal(SIGPIPE, SIG_IGN);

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

    if (set_nonblock(listenfd) < 0)
    {
        perror("fcntl");
        close(listenfd);
        exit(1);
    }

    pthread_t tid;

    pthread_create(&tid, NULL, command_handler, NULL);
    pthread_detach(tid);

    printf("Server is listening on port %d, type bye to stop.\n", PORT);

    int clients[MAX_CLIENTS];
    int count = 0;
    char buf[BUFSIZE];
    char msg[] = "Connect succeed. Please send a message to me.";

    while (!stop)
    {
        struct sockaddr_in cliaddr;
        socklen_t clilen = sizeof(cliaddr);

        int connfd = accept(listenfd, (struct sockaddr *)&cliaddr, &clilen);

        if (connfd >= 0)
        {
            if (count < MAX_CLIENTS)
            {
                set_nonblock(connfd);
                clients[count++] = connfd;

                printf("[Accept] Client %s:%d connected.\n",
                       inet_ntoa(cliaddr.sin_addr), ntohs(cliaddr.sin_port));

                send(connfd, msg, strlen(msg), 0);
            }
            else
            {
                printf("[Reject] Too many clients, connection closed.\n");
                close(connfd);
            }
        }
        else if (errno != EWOULDBLOCK && errno != EAGAIN)
        {
            perror("accept");
        }

        for (int i = 0; i < count; i++)
        {
            memset(buf, 0, sizeof(buf));

            ssize_t n = recv(clients[i], buf, sizeof(buf) - 1, 0);

            if (n > 0)
            {
                struct sockaddr_in peeraddr;
                socklen_t peerlen = sizeof(peeraddr);

                getpeername(clients[i], (struct sockaddr *)&peeraddr, &peerlen);

                printf("[Recv] Client %s:%d: %s\n",
                       inet_ntoa(peeraddr.sin_addr), ntohs(peeraddr.sin_port), buf);

                close(clients[i]);

                for (int j = i; j < count - 1; j++)
                    clients[j] = clients[j + 1];

                count--;
                i--;
            }
            else if (n == 0)
            {
                struct sockaddr_in peeraddr;
                socklen_t peerlen = sizeof(peeraddr);

                getpeername(clients[i], (struct sockaddr *)&peeraddr, &peerlen);

                printf("[Close] Client %s:%d disconnected.\n",
                       inet_ntoa(peeraddr.sin_addr), ntohs(peeraddr.sin_port));

                close(clients[i]);

                for (int j = i; j < count - 1; j++)
                    clients[j] = clients[j + 1];

                count--;
                i--;
            }
            else if (errno != EWOULDBLOCK && errno != EAGAIN)
            {
                perror("recv");
                close(clients[i]);

                for (int j = i; j < count - 1; j++)
                    clients[j] = clients[j + 1];

                count--;
                i--;
            }
        }
    }

    char bye_msg[] = "Server is shutting down. Bye.";

    for (int i = 0; i < count; i++)
    {
        send(clients[i], bye_msg, strlen(bye_msg), 0);
        close(clients[i]);
    }

    close(listenfd);

    printf("[Stop] Server stopped, %d client(s) closed.\n", count);

    return 0;
}
