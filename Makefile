CC = gcc
CFLAGS = -Wall -Wextra -std=c11 -g -Iinclude
TARGET = ct

SRCS = $(addprefix src/, main.c input_buffer.c parser.c table.c execute.c pager.c)
HEADERS = $(addprefix include/, input_buffer.h parserr.h table.h execute.h pager.h where.h)
OBJS = $(patsubst src/%.c, build/%.o, $(SRCS))

.PHONY: all run clean rebuild

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS)

build/%.o: src/%.c $(HEADERS)
	@mkdir -p build
	$(CC) $(CFLAGS) -c $< -o $@

run: $(TARGET)
	./$(TARGET).exe

clean:
	rm -rf build $(TARGET) $(TARGET).exe

rebuild: clean all