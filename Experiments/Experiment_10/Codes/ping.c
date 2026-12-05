#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <stdint.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <arpa/inet.h>
#include <netdb.h>

#define DATA_SIZE 56
#define PACKET_SIZE (8 + DATA_SIZE)
#define MAX_PACKETS 4
#define TIMEOUT_SEC 1

typedef struct icmp_header
{
    uint8_t type;
    uint8_t code;
    uint16_t checksum;
    uint16_t id;
    uint16_t sequence;
} icmp_header;

static int sockfd;
static struct sockaddr_in dest;
static char dest_ip[INET_ADDRSTRLEN];
static int pid;
static int sent;
static int received;
static double rtt_min;
static double rtt_max;
static double rtt_sum;

static uint16_t checksum(void *buf, int len)
{
    uint32_t sum = 0;
    uint16_t *p = buf;

    while (len > 1)
    {
        sum += *p++;
        len -= 2;
    }

    if (len == 1)
        sum += *(uint8_t *)p;

    sum = (sum >> 16) + (sum & 0xffff);
    sum += (sum >> 16);

    return (uint16_t)(~sum);
}

static double now_ms(void)
{
    struct timeval tv;

    gettimeofday(&tv, NULL);

    return tv.tv_sec * 1000.0 + tv.tv_usec / 1000.0;
}

static void send_request(int seq)
{
    uint8_t buf[PACKET_SIZE];
    icmp_header *icmp = (icmp_header *)buf;
    struct timeval *tv;

    memset(buf, 0, sizeof(buf));

    icmp->type = 8;
    icmp->code = 0;
    icmp->id = htons(pid);
    icmp->sequence = htons(seq);

    tv = (struct timeval *)(buf + sizeof(icmp_header));
    gettimeofday(tv, NULL);

    for (int i = sizeof(icmp_header) + sizeof(struct timeval); i < PACKET_SIZE; i++)
        buf[i] = (uint8_t)i;

    icmp->checksum = 0;
    icmp->checksum = checksum(buf, PACKET_SIZE);

    if (sendto(sockfd, buf, PACKET_SIZE, 0,
               (struct sockaddr *)&dest, sizeof(dest)) < 0)
        perror("sendto");

    sent++;
}

static int recv_reply(int seq, double *rtt)
{
    uint8_t buf[1500];
    struct sockaddr_in from;
    socklen_t fromlen;
    double start = now_ms();

    while (now_ms() - start < TIMEOUT_SEC * 1000)
    {
        ssize_t n;
        struct iphdr *ip;
        icmp_header *icmp;
        int ip_len;
        int icmp_len;
        uint16_t saved;
        uint16_t calc;
        struct timeval *tv;
        struct timeval now;

        fromlen = sizeof(from);
        n = recvfrom(sockfd, buf, sizeof(buf), 0,
                     (struct sockaddr *)&from, &fromlen);

        if (n < 0)
        {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                continue;

            perror("recvfrom");
            return -1;
        }

        ip = (struct iphdr *)buf;
        ip_len = ip->ihl * 4;

        if (n < ip_len + (int)sizeof(icmp_header))
            continue;

        icmp = (icmp_header *)(buf + ip_len);
        icmp_len = n - ip_len;

        if (icmp->type != 0 || ntohs(icmp->id) != pid ||
            ntohs(icmp->sequence) != seq)
            continue;

        saved = icmp->checksum;
        icmp->checksum = 0;
        calc = checksum(icmp, icmp_len);
        icmp->checksum = saved;

        if (calc != saved)
        {
            printf("校验和错误，丢弃该报文\n");
            continue;
        }

        tv = (struct timeval *)((uint8_t *)icmp + sizeof(icmp_header));
        gettimeofday(&now, NULL);
        *rtt = (now.tv_sec - tv->tv_sec) * 1000.0 +
               (now.tv_usec - tv->tv_usec) / 1000.0;

        printf("%d bytes from %s: icmp_seq=%d ttl=%d time=%.3f ms\n",
               icmp_len, inet_ntoa(from.sin_addr), seq, ip->ttl, *rtt);

        return 0;
    }

    return -1;
}

int main(int argc, char *argv[])
{
    struct hostent *host;
    struct timeval tv;

    if (argc < 2)
    {
        printf("用法: %s <目的主机IP或域名>\n", argv[0]);
        return 1;
    }

    host = gethostbyname(argv[1]);

    if (host == NULL)
    {
        printf("无法解析主机: %s\n", argv[1]);
        return 1;
    }

    memset(&dest, 0, sizeof(dest));
    dest.sin_family = AF_INET;
    memcpy(&dest.sin_addr, host->h_addr_list[0], sizeof(dest.sin_addr));
    inet_ntop(AF_INET, &dest.sin_addr, dest_ip, sizeof(dest_ip));

    sockfd = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);

    if (sockfd < 0)
    {
        perror("socket");
        return 1;
    }

    tv.tv_sec = TIMEOUT_SEC;
    tv.tv_usec = 0;
    setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    pid = getpid() & 0xffff;

    printf("PING %s (%s): %d data bytes\n", argv[1], dest_ip, DATA_SIZE);

    for (int i = 1; i <= MAX_PACKETS; i++)
    {
        double rtt;

        send_request(i);

        if (recv_reply(i, &rtt) == 0)
        {
            received++;
            rtt_sum += rtt;

            if (received == 1 || rtt < rtt_min)
                rtt_min = rtt;

            if (received == 1 || rtt > rtt_max)
                rtt_max = rtt;
        }

        if (i < MAX_PACKETS)
            sleep(1);
    }

    printf("\n--- %s ping statistics ---\n", dest_ip);
    printf("%d packets transmitted, %d received, %d%% packet loss\n",
           sent, received, (sent - received) * 100 / sent);

    if (received > 0)
        printf("rtt min/avg/max = %.3f/%.3f/%.3f ms\n",
               rtt_min, rtt_sum / received, rtt_max);

    close(sockfd);

    return 0;
}
