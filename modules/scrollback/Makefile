# Makefile for scrollback module
#
# This is invoked by the top-level Makefile with:
#   OUTDIR, LIBDIR, CFLAGS, LDFLAGS set appropriately.

MODULE_NAME := scrollback
MODULE_SRC  := gst-scrollback-module.c

CC      ?= gcc
CFLAGS  ?= $(shell pkg-config --cflags glib-2.0 gobject-2.0 gmodule-2.0 x11 xft) -fPIC -I../../src
LDFLAGS ?= -shared

.PHONY: all clean

all: $(OUTDIR)/$(MODULE_NAME).so

$(OUTDIR)/$(MODULE_NAME).so: $(MODULE_SRC) $(wildcard *.h)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(MODULE_SRC) -L$(LIBDIR) -lgst $(shell pkg-config --libs glib-2.0 gobject-2.0 gmodule-2.0 gio-2.0 json-glib-1.0 x11 xft)

clean:
	rm -f $(OUTDIR)/$(MODULE_NAME).so
