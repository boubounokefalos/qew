# usbmidi: the PSP as a USB-MIDI device (kernel PRX the EBOOT loads).
TARGET = usbmidi
OBJS = main.o
PRX_EXPORTS = exports.exp

BUILD_PRX = 1
PSP_FW_VERSION = 660
USE_KERNEL_LIBS = 1

CFLAGS = -Os -G0 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-format-truncation
ASFLAGS = $(CFLAGS)
LIBS = -lpspusbbus_driver -lpspctrl_driver -lpspsysclib_kernel_660 -lpspthreadman_kernel_660 -lpspsysmem_kernel_660

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak

main.o: main.c usbmidi.h
