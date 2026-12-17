CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -static
TARGET := l3-switch
SRCS := src/main.c src/l2.c src/l3.c src/trace.c

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRCS) src/l2.h
	$(CC) $(CFLAGS) -o $@ $(SRCS)

clean:
	rm -f $(TARGET)
