CC = gcc
CFLAGS = -Wall -Wextra -O2 -pthread

COMMON = common/tftp.c common/tftp.h

all: tftp_server tftp_client

tftp_server: server/server.c $(COMMON)
	$(CC) $(CFLAGS) -o $@ server/server.c common/tftp.c

tftp_client: client/client.c $(COMMON)
	$(CC) $(CFLAGS) -o $@ client/client.c common/tftp.c

clean:
	rm -f tftp_server tftp_client server/server client/client

.PHONY: all clean
