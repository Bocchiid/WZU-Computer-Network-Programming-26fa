/** common/tftp.h */

#ifndef TFTP_H
#define TFTP_H

#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include <netinet/in.h>

#define TFTP_PORT 69
#define TFTP_BLKSIZE 512
#define TFTP_TIMEOUT_SEC 3
#define TFTP_MAX_RETRY 5
#define TFTP_DALLY_SEC 4

/** wait_ack result */
#define WAIT_OK 0
#define WAIT_TIMEOUT 1
#define WAIT_FAIL -1

/** opcode */
#define OP_RRQ 1   /** Read request */
#define OP_WRQ 2   /** Write request */
#define OP_DATA 3  /** Data */
#define OP_ACK 4   /** Acknowledgment */
#define OP_ERROR 5 /** Error */

/** error codes */
#define ERR_UNDEFINED 0      /** Not defined, see error message (if any). */
#define ERR_FILE_NOT_FOUND 1 /** File not found. */
#define ERR_ACCESS 2         /** Access violation. */
#define ERR_DISK_FULL 3      /** Disk full or allocation exceeded. */
#define ERR_ILLEGAL_OP 4     /** Illegal TFTP operation. */
#define ERR_UNKNOWN_TID 5    /** Unknown transfer ID. */
#define ERR_FILE_EXISTS 6    /** File already exists. */
#define ERR_NO_USER 7        /** No such user. */

typedef struct tftp_data
{
    uint16_t opcode;
    uint16_t block;
    char data[TFTP_BLKSIZE];
} __attribute__((packed)) tftp_data;

typedef struct tftp_ack
{
    uint16_t opcode;
    uint16_t block;
} __attribute__((packed)) tftp_ack;

/** Build packets. Return total size, or 0 if too long. */
size_t build_ack(char *buf, uint16_t block);
size_t build_error(char *buf, uint16_t code, const char *msg);
size_t build_data(char *buf, uint16_t block, const char *data, size_t len);
size_t build_request(char *buf, size_t bufsize, uint16_t opcode,
                     const char *filename, const char *mode);

/** Parse rrq/wrq. Success: 0, Fail: -1 */
int parse_request(char *buf, size_t len, char **filename, char **mode);

/** Shared network helpers. */
int same_peer(const struct sockaddr_in *a, const struct sockaddr_in *b);
void send_error_pkt(int sock, const struct sockaddr_in *to, socklen_t tolen,
                    uint16_t code, const char *msg);
void print_tftp_error(const char *buf, ssize_t n);
void set_timeout(int sock, int sec);

/** Wait for ACK of block. First reply from server IP learns the server TID. */
int wait_ack(int sock, const struct sockaddr_in *serv,
             struct sockaddr_in *peer, socklen_t *peer_len,
             int *locked, uint16_t block, int server_side);

/** Send one DATA block and retransmit on timeout. Return 0 or -1. */
int send_data_block(int sock, const struct sockaddr_in *serv,
                    struct sockaddr_in *peer, socklen_t *peer_len,
                    int *locked, uint16_t block,
                    const char *data, size_t len,
                    int server_side, const char *name);

/** Keep socket open after final ACK and answer repeated final DATA. */
void dally_data(int sock, const struct sockaddr_in *peer, socklen_t peer_len,
                uint16_t block);

/** Console and path helpers shared by server and client. */
void trim_line(char *s);
int read_input(const char *prompt, char *buf, size_t size);
int parse_port(const char *s);
int ensure_dir(const char *path);

/** Directory containing the running binary plus "/relative_path". Return 0 or -1. */
int default_dir(char *out, size_t size, const char *relative_path);

#endif
