CC      ?= gcc
CFLAGS  := -O2 -Wall -Wextra -std=c11
LDFLAGS := -lncurses

TARGET  := plic-inspector
SRCS    := plic_inspector.c
HEADERS := plic.h

all: $(TARGET)

$(TARGET): $(SRCS) $(HEADERS)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDFLAGS)

clean:
	rm -f $(TARGET)

install: $(TARGET)
	install -m 755 $(TARGET) /usr/local/bin/

.PHONY: all clean install
