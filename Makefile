# Qew: the PSP as a USB-MIDI controller (for Mixxx, or any MIDI program).
# `make` builds prx/usbmidi and the EBOOT; copy EBOOT.PBP + usbmidi.prx to
# ms0:/PSP/GAME/QEW/.
TARGET = qew
OBJS = src/main.o src/gfx.o src/engine.o src/bpm.o
INCDIR = prx/usbmidi

BUILD_PRX = 1
PSP_FW_VERSION = 660

CFLAGS = -O2 -G0 -Wall -ffast-math
LIBS = -lpspmp3 -lpspaudio -lpsputility -lpspgu -lpspge -lpsppower -lm -lpspsystemctrl_user -lpspkubridge -lpspusb

EXTRA_TARGETS = EBOOT.PBP usbmidi.prx
PSP_EBOOT_TITLE = Qew
# XMB art, made by tools/make_art.py
PSP_EBOOT_ICON = art/ICON0.PNG
PSP_EBOOT_PIC1 = art/PIC1.PNG
# the animated icon, made by tools/make_icon1.sh
PSP_EBOOT_ICON1 = art/ICON1.PMF

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak

src/main.o: src/main.c src/proto.h src/engine.h src/gfx.h build/atlas.h prx/usbmidi/usbmidi.h
src/gfx.o: src/gfx.c src/gfx.h build/atlas.h
src/engine.o: src/engine.c src/engine.h src/proto.h src/bpm.h src/stretch.h src/fx.h
src/bpm.o: src/bpm.c src/bpm.h

# the atlas is baked on the PC from the fonts and shape painters in tools/
build/atlas.h: tools/bake_atlas.py
	mkdir -p build
	python3 -I tools/bake_atlas.py $@ build/atlas_preview.png

usbmidi.prx: prx/usbmidi/main.c prx/usbmidi/usbmidi.h prx/usbmidi/exports.exp
	$(MAKE) -C prx/usbmidi
	cp prx/usbmidi/usbmidi.prx .

# the EBOOT is repacked when the XMB art changes
EBOOT.PBP: art/ICON0.PNG art/ICON1.PMF art/PIC1.PNG
