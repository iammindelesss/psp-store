TARGET = PSPSTORE

OBJS = src/main.o \
       src/core/app.o \
       src/core/state.o \
       src/catalogue/catalogue.o \
       src/catalogue/catalogue_storage.o \
       src/catalogue/catalogue_manifest.o \
       src/graphics/graphics.o \
       src/graphics/primitives.o \
       src/graphics/text.o \
       src/input/controller.o \
       src/input/keyboard.o \
       src/network/network.o \
       src/network/http.o \
       src/network/catalogue_sync.o \
       src/network/companion.o \
       src/network/download.o \
       src/network/https_probe.o \
       src/ui/navigation.o \
       src/ui/components.o \
       src/ui/screens/screen.o

CFLAGS = -O2 -G0 -Wall
CXXFLAGS = $(CFLAGS) -fno-exceptions -fno-rtti
ASFLAGS = $(CFLAGS)

LIBS = -lpspgu -lpspdisplay -lpspctrl -lpsputility \
       -Wl,--start-group \
       -lpsphttp -lpspssl -lpspnet -lpspnet_inet -lpspnet_apctl \
       -lpspnet_resolver -lpspwlan -lpsprtc \
       -Wl,--end-group

EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = PSP STORE

INCDIR = src

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak