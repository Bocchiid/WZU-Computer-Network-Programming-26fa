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
#define BUFSIZE 1024

typedef struct client_node
{
    int fd;
    struct sockaddr_in addr;
    struct client_node *next;
} client_node;

client_node *head = NULL;

void add_client(int fd, struct sockaddr_in addr)
{
    client_node *node = malloc(sizeof(client_node));

    if (node == NULL)
    {
        perror("malloc");
        return;
    }

    node->fd = fd;
    node->addr = addr;
    node->next = head;
    head = node;
}

void remove_client(int fd)
{
    client_node *p = head;
    client_node *prev = NULL;

    while (p != NULL)
    {
        if (p->fd == fd)
        {
            if (prev == NULL)
                head = p->next;
            else
                prev->next = p->next;

            free(p);
            return;
        }

        prev = p;
        p = p->next;
    }
}

void close_all_clients(const char *msg)
{
    client_node *p = head;
    int count = 0;

    while (p != NULL)
    {
        client_node *next = p->next;

        send(p->fd, msg, strlen(msg), 0);
        close(p->fd);
        free(p);
        count++;

        p = next;
    }

    head = NULL;
    printf("[Stop] Server stopped, %d client(s) closed.\n", count);
}

int get_maxfd(int listenfd)
{
    int maxfd = listenfd;

    if (STDIN_FILENO > maxfd)
        maxfd = STDIN_FILENO;

    client_node *p = head;

    while (p != NULL)
    {
        if (p->fd > maxfd)
            maxfd = p->fd;

        p = p->next;
    }

    return maxfd;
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

    printf("Server is listening on port %d, type bye to stop.\n", PORT);

    fd_set allfds;
    fd_set readfds;

    FD_ZERO(&allfds);
    FD_SET(listenfd, &allfds);
    FD_SET(STDIN_FILENO, &allfds);

    int maxfd = get_maxfd(listenfd);

    while (1)
    {
        readfds = allfds;

        int n = select(maxfd + 1, &readfds, NULL, NULL, NULL);

        if (n < 0)
        {
            if (errno == EINTR)
                continue;

            perror("select");
            break;
        }

        if (FD_ISSET(STDIN_FILENO, &readfds))
        {
            char cmd[64];

            if (fgets(cmd, sizeof(cmd), stdin) == NULL)
                break;

            cmd[strcspn(cmd, "\r\n")] = '\0';

            if (!strcmp(cmd, "bye"))
            {
                close_all_clients("Server is shutting down. Bye.");
                break;
            }
        }

        if (FD_ISSET(listenfd, &readfds))
        {
            struct sockaddr_in cliaddr;
            socklen_t clilen = sizeof(cliaddr);

            int connfd = accept(listenfd, (struct sockaddr *)&cliaddr, &clilen);

            if (connfd < 0)
            {
                perror("accept");
            }
            else
            {
                add_client(connfd, cliaddr);
                FD_SET(connfd, &allfds);
                maxfd = get_maxfd(listenfd);

                printf("[Accept] Client %s:%d connected.\n",
                       inet_ntoa(cliaddr.sin_addr), ntohs(cliaddr.sin_port));
            }
        }

        client_node *p = head;

        while (p != NULL)
        {
            client_node *next = p->next;

            if (FD_ISSET(p->fd, &readfds))
            {
                char buf[BUFSIZE];
                memset(buf, 0, sizeof(buf));

                ssize_t n = recv(p->fd, buf, sizeof(buf) - 1, 0);

                if (n > 0)
                {
                    printf("[Recv] Client %s:%d: %s\n",
                           inet_ntoa(p->addr.sin_addr), ntohs(p->addr.sin_port), buf);

                    send(p->fd, buf, n, 0);

                    printf("[Echo] Client %s:%d: %s\n",
                           inet_ntoa(p->addr.sin_addr), ntohs(p->addr.sin_port), buf);
                }
                else
                {
                    if (n == 0)
                        printf("[Close] Client %s:%d disconnected.\n",
                               inet_ntoa(p->addr.sin_addr), ntohs(p->addr.sin_port));
                    else
                        perror("recv");

                    FD_CLR(p->fd, &allfds);
                    close(p->fd);
                    remove_client(p->fd);
                    maxfd = get_maxfd(listenfd);
                }
            }

            p = next;
        }
    }

    close(listenfd);

    return 0;
}
