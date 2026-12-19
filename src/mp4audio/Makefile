CC = C:/w64devkit/bin/gcc.exe
STRIP = C:/w64devkit/bin/strip.exe
RM = C:/w64devkit/bin/rm.exe -f
CPPFLAGS += -DMP4AUDIO -D__USE_MINGW_ANSI_STDIO=0 -I.
CFLAGS = -std=c11 -Oz -Wall -Wextra -ffunction-sections -fno-ident
DEBUG_CFLAGS = -std=c11 -O0 -g -Wall -Wextra -DDEBUG
LDFLAGS = -static -municode -Wl,--gc-sections

SOURCES = mp4audio.c adts.c m4a.c
HEADERS = aac.h mp4_boxes.h m4a.h
TARGET = mp4audio.exe
DEBUG_TARGET = mp4audio-debug.exe

.PHONY: all debug clean
all: $(TARGET)

debug: $(DEBUG_TARGET)

$(TARGET): $(SOURCES) $(HEADERS) Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SOURCES) $(LDFLAGS) -o $@
	$(STRIP) $@

$(DEBUG_TARGET): $(SOURCES) $(HEADERS) Makefile
	$(CC) $(CPPFLAGS) $(DEBUG_CFLAGS) $(SOURCES) $(LDFLAGS) -o $@

clean:
	$(RM) $(TARGET) $(DEBUG_TARGET)
