CC = gcc
SANITIZE = 
CFLAGS = -Wall -Wextra -std=c11 -g -O3 -march=native -Iinclude $(SANITIZE)
LDFLAGS = 
TARGET = ct

SRCS = $(addprefix src/, main.c input_buffer.c parser.c table.c execute.c pager.c where.c btree.c wal.c)
HEADERS = $(addprefix include/, input_buffer.h parserr.h table.h execute.h pager.h where.h btree.h cursor.h wal.h page.h)
OBJS = $(patsubst src/%.c, build/%.o, $(SRCS))

.PHONY: all run clean rebuild

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)

build/%.o: src/%.c $(HEADERS) | build
	$(CC) $(CFLAGS) -c $< -o $@

build:
	@mkdir -p build

run: $(TARGET)
	./$(TARGET).exe

clean:
	rm -rf build $(TARGET) $(TARGET).exe

rebuild: clean all