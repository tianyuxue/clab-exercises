CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -static
TARGET := l3-switch
SRCS := src/main.c src/br_fdb.c src/br_forward.c src/br_l3.c src/trace.c

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRCS) src/br_private.h
	$(CC) $(CFLAGS) -o $@ $(SRCS)

clean:
	rm -f $(TARGET)
