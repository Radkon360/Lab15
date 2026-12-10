CC=gcc
CFLAGS=-Wall -Wextra -g -pthread
LDFLAGS=-pthread -lrt
SOURCES=chat.c history.c
OBJECTS=$(SOURCES:.c=.o)
EXECUTABLE=chat

all: $(EXECUTABLE)

$(EXECUTABLE): $(OBJECTS)
	$(CC) $(OBJECTS) $(LDFLAGS) -o $@

%.o: %.c history.h
	$(CC) $(CFLAGS) -c $< -o $@

# run the automatic test (two chat programs talking to each other)
test: all
	./test_chat.sh

# same test under valgrind to look for memory errors and leaks
memcheck: all
	CHAT="valgrind --leak-check=full --error-exitcode=1 -q ./chat" ./test_chat.sh

clean:
	rm -f $(OBJECTS) $(EXECUTABLE) chat_asan

.PHONY: all test memcheck clean
