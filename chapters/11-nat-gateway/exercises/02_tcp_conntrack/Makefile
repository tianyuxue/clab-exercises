CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -static
TARGET := nat-gateway
SRCS := src/main.c src/l2.c src/l3.c src/nat.c src/nat_port.c src/ct_table.c src/conntrack.c src/trace.c

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRCS) src/l2.h src/l3.h src/nat.h src/conntrack.h src/trace.h
	$(CC) $(CFLAGS) -o $@ $(SRCS)

clean:
	rm -f $(TARGET)
