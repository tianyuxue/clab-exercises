CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -static
TARGET := l2-switch
SRCS := src/main.c src/br_fdb.c src/br_forward.c src/trace.c

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRCS) src/br_private.h
	$(CC) $(CFLAGS) -o $@ $(SRCS)

clean:
	rm -f $(TARGET)
