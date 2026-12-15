CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -static
TARGET := nat-gateway
SRCS := src/main.c src/br_fdb.c src/br_forward.c src/l3.c src/nat.c src/conntrack.c src/trace.c

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRCS) src/br_private.h src/l3.h src/nat.h src/conntrack.h src/trace.h
	$(CC) $(CFLAGS) -o $@ $(SRCS)

clean:
	rm -f $(TARGET)
