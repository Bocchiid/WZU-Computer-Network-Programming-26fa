#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <string.h>
#include <fcntl.h>
#include <signal.h>
#include <pthread.h>
#include <semaphore.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define PORT 8888
#define BUFSIZE 1024
#define QUEUE_SIZE 64


typedef struct message
{
    char data[BUFSIZE];
    int len;
    struct sockaddr_in client;
    socklen_t client_len;
} message;


typedef struct msg_queue
{
    message items[QUEUE_SIZE];
    int head;
    int tail;
    int count;
    pthread_mutex_t lock;
    sem_t item_count;
} msg_queue;

int sockfd;
msg_queue queue;


int decode_message(char *buf, int n)
{
    int i;


    if (n <= 0 || n > BUFSIZE)
        return -1;


    if (buf[n - 1] != '\0')
        return -1;


    if ((int)strlen(buf) != n - 1)
        return -1;


    for (i = 0; i < n - 1; i++)
    {
        if ((unsigned char)buf[i] < 0x20 && buf[i] != '\t')
            return -1;
    }

    return n - 1;
}


int push_message(message *msg)
{
    int ok = 0;

    pthread_mutex_lock(&queue.lock);

    if (queue.count < QUEUE_SIZE)
    {
        queue.items[queue.tail] = *msg;

        queue.tail = (queue.tail + 1) % QUEUE_SIZE;
        queue.count++;
        ok = 1;
    }

    pthread_mutex_unlock(&queue.lock);

    return ok;
}


int pop_message(message *msg)
{
    int ok = 0;

    pthread_mutex_lock(&queue.lock);

    if (queue.count > 0)
    {
        *msg = queue.items[queue.head];
        queue.head = (queue.head + 1) % QUEUE_SIZE;
        queue.count--;
        ok = 1;
    }

    pthread_mutex_unlock(&queue.lock);

    return ok;
}


void sigio_handler(int sig)
{
    char buf[BUFSIZE];
    char ip[INET_ADDRSTRLEN];
    message msg;


    while (1)
    {
        msg.client_len = sizeof(msg.client);

        int n = recvfrom(sockfd, buf, BUFSIZE, 0,
                         (struct sockaddr *)&msg.client, &msg.client_len);

        if (n < 0)
        {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                break;

            perror("recvfrom");
            break;
        }

        int len = decode_message(buf, n);

        if (len < 0)
        {
            inet_ntop(AF_INET, &msg.client.sin_addr, ip, sizeof(ip));

            printf("[Drop] invalid message from %s:%d\n",
                   ip, ntohs(msg.client.sin_port));

            continue;
        }

        memcpy(msg.data, buf, n);
        msg.len = n;

        inet_ntop(AF_INET, &msg.client.sin_addr, ip, sizeof(ip));

        printf("[Recv] SIGIO thread got %d chars from %s:%d: %s\n",
               len, ip, ntohs(msg.client.sin_port), buf);


        if (push_message(&msg))
            sem_post(&queue.item_count);
        else
            printf("[Drop] message queue is full\n");
    }
}


void *recv_thread(void *arg)
{
    sigset_t set;

    sigemptyset(&set);
    sigaddset(&set, SIGIO);

    if (pthread_sigmask(SIG_UNBLOCK, &set, NULL) != 0)
        perror("pthread_sigmask");

    pid_t tid = syscall(SYS_gettid);


    if (fcntl(sockfd, F_SETOWN, tid) < 0)
        perror("fcntl F_SETOWN");

    int flags = fcntl(sockfd, F_GETFL, 0);


    if (flags < 0 || fcntl(sockfd, F_SETFL, flags | O_ASYNC | O_NONBLOCK) < 0)
        perror("fcntl F_SETFL");

    printf("Receiver thread %d is waiting for SIGIO.\n", tid);


    while (1)
        pause();

    return NULL;
}

int main()
{

    sockfd = socket(AF_INET, SOCK_DGRAM, 0);

    if (sockfd < 0)
    {
        perror("socket");
        exit(1);
    }

    int opt = 1;

    setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in servaddr = {0};
    servaddr.sin_family = AF_INET;
    servaddr.sin_addr.s_addr = htonl(INADDR_ANY);
    servaddr.sin_port = htons(PORT);

    if (bind(sockfd, (struct sockaddr *)&servaddr, sizeof(servaddr)) < 0)
    {
        perror("bind");
        close(sockfd);
        exit(1);
    }

    pthread_mutex_init(&queue.lock, NULL);

    sem_init(&queue.item_count, 0, 0);


    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigio_handler;
    sa.sa_flags = SA_RESTART;
    sigemptyset(&sa.sa_mask);

    if (sigaction(SIGIO, &sa, NULL) < 0)
    {
        perror("sigaction");
        close(sockfd);
        exit(1);
    }


    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGIO);
    pthread_sigmask(SIG_BLOCK, &set, NULL);

    pthread_t tid;

    if (pthread_create(&tid, NULL, recv_thread, NULL) != 0)
    {
        perror("pthread_create");
        close(sockfd);
        exit(1);
    }


    pthread_detach(tid);

    printf("Server is listening on port %d.\n", PORT);


    while (1)
    {
        sem_wait(&queue.item_count);

        message msg;

        if (!pop_message(&msg))
            continue;

        sendto(sockfd, msg.data, msg.len, 0,
               (struct sockaddr *)&msg.client, msg.client_len);

        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &msg.client.sin_addr, ip, sizeof(ip));

        printf("[Send] main thread echoed %d chars to %s:%d: %s\n",
               msg.len - 1, ip, ntohs(msg.client.sin_port), msg.data);
    }

    close(sockfd);

    return 0;
}
