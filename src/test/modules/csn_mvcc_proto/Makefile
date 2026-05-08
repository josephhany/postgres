# src/test/modules/csn_mvcc_proto/Makefile

MODULE_big = csn_mvcc_proto
OBJS = \
	$(WIN32RES) \
	csn_mvcc_proto.o
PGFILEDESC = "csn_mvcc_proto - CSN MVCC publication prototype"

EXTENSION = csn_mvcc_proto
DATA = csn_mvcc_proto--1.0.sql

TAP_TESTS = 1

ifdef USE_PGXS
PG_CONFIG = pg_config
PGXS := $(shell $(PG_CONFIG) --pgxs)
include $(PGXS)
else
subdir = src/test/modules/csn_mvcc_proto
top_builddir = ../../../..
include $(top_builddir)/src/Makefile.global
include $(top_srcdir)/contrib/contrib-global.mk
endif
