CC = gcc

CFLAGS = -g -std=c17 -D_POSIX_C_SOURCE=200809L \
		 -Wall -Werror -Wextra \
		 -Wcast-align -Wconversion -Wfloat-equal -Wformat=2 -Wnull-dereference -Wshadow -Wsign-conversion -Wswitch-enum -Wundef -Wunreachable-code -Wunused \
 		 -fsanitize=undefined \
		 -pthread

ifneq ($(shell uname -s),Darwin) # if not MacOS
	CFLAGS += -fmax-errors=5
endif

all: cloudIST client/client

COMMON_H = datacenter.h constants.h protocol.h resources.h

cloudIST: main.c $(COMMON_H) parser.o datacenter.o datacenter_utils.o resources.o filesystem.o io.o
	$(CC) $(CFLAGS) $(SLEEP) -o cloudIST main.c parser.o datacenter.o datacenter_utils.o resources.o filesystem.o io.o -lm

client/client: client/client.c client/api.c client/api.h $(COMMON_H) io.o parser.o filesystem.o
	$(CC) $(CFLAGS) -o client/client client/client.c client/api.c io.o parser.o filesystem.o

%.o: %.c %.h $(COMMON_H)
	$(CC) $(CFLAGS) -c ${@:.o=.c}

run: cloudIST
	@./cloudIST

clean:
	rm -f *.o cloudIST client/client

format:
	@which clang-format >/dev/null 2>&1 || echo "Please install clang-format to run this command"
	clang-format -i *.c *.h