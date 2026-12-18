CC ?= cc
CFLAGS ?= -O3 -Wall -Wextra -std=c11

TARGET = fastcdc64

.PHONY: all clean

all: $(TARGET)

$(TARGET): fastcdc.c fastcdc_core.c fastcdc.h
	$(CC) $(CFLAGS) fastcdc.c fastcdc_core.c -o $(TARGET)

clean:
	rm -f $(TARGET) *.o
