# Builds nai.bin with FPDoom's runtime.
# This directory must be placed inside an FPDoom source tree (next to fptest/), see build.sh.
NAME = nai
TWO_STAGE = 0

APP_SRCS = main_fp nai ui c166
APP_OBJS1 = $(APP_SRCS:%=$(OBJDIR)/app/%.o)
APP_OBJS2 =

include ../buildinc.make

APP_CFLAGS += -std=c99 -O2
APP_CFLAGS += -I$(SYSDIR)
