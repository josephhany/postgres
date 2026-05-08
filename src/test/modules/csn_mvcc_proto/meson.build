# Copyright (c) 2026, PostgreSQL Global Development Group

csn_mvcc_proto_sources = files(
  'csn_mvcc_proto.c',
)

if host_system == 'windows'
  csn_mvcc_proto_sources += rc_lib_gen.process(win32ver_rc, extra_args: [
    '--NAME', 'csn_mvcc_proto',
    '--FILEDESC', 'csn_mvcc_proto - CSN MVCC publication prototype',])
endif

csn_mvcc_proto = shared_module('csn_mvcc_proto',
  csn_mvcc_proto_sources,
  kwargs: pg_test_mod_args,
)
test_install_libs += csn_mvcc_proto

test_install_data += files(
  'csn_mvcc_proto.control',
  'csn_mvcc_proto--1.0.sql',
)

tests += {
  'name': 'csn_mvcc_proto',
  'sd': meson.current_source_dir(),
  'bd': meson.current_build_dir(),
  'tap': {
    'tests': [
      't/001_csn_mvcc_proto.pl',
    ],
  },
}
