CC = gcc
CFLAGS = -Wall -Wextra -g
LIBS = -lpthread

all: server client

server: server.c
	$(CC) $(CFLAGS) -o server server.c $(LIBS)
	@echo "✅ Servidor compilado"

client: client.c
	$(CC) $(CFLAGS) -o client client.c $(LIBS)
	@echo "✅ Cliente compilado"

clean:
	rm -f server client

.PHONY: all clean
