# PostgreSQL Development Notes

## Cursor Cloud specific instructions

### Overview

This is the PostgreSQL 19devel source tree — a C-based ORDBMS. The primary build system is **Meson + Ninja**; the legacy system is **Autoconf + Make**.

### Build

The Meson build directory is at `/workspace/build` (debug mode, with `cassert=true`). After the update script runs, the build is ready. To rebuild after source changes:

```
ninja -C build
```

To do a full install into a temporary prefix (needed to run the server or use CLI tools):

```
DESTDIR=$(pwd)/build/tmp_install ninja -C build install
```

The installed binaries are then at `build/tmp_install/usr/local/pgsql/bin/`. You must set `LD_LIBRARY_PATH` to include `build/tmp_install/usr/local/pgsql/lib/x86_64-linux-gnu` when running them.

### Running the server

```bash
export PG_PREFIX=/workspace/build/tmp_install/usr/local/pgsql
export PATH=$PG_PREFIX/bin:$PATH
export LD_LIBRARY_PATH=$PG_PREFIX/lib/x86_64-linux-gnu:$LD_LIBRARY_PATH

initdb -D /tmp/pgdata
pg_ctl -D /tmp/pgdata -l /tmp/pg.log start
psql -d postgres
```

Stop with: `pg_ctl -D /tmp/pgdata stop`

### Testing

**Regression tests** (core SQL tests, no running server needed):

```
meson test -C build --suite setup --suite regress --print-errorlogs --no-rebuild
```

**TAP tests** (Perl-based, covers utilities like initdb, pg_dump, etc.):

```
meson test -C build "initdb/001_initdb" --print-errorlogs --no-rebuild
```

**List all available tests:**

```
meson test -C build --list
```

**Run all tests** (takes a long time):

```
meson test -C build --print-errorlogs --no-rebuild --num-processes 4
```

### Lint / code quality

- **Perl lint**: `perl src/tools/perlcheck/pgperlcritic` (requires uncommitted Perl file changes to find files to check)
- **Docs build**: `ninja -C build docs` (validates SGML documentation)

### Gotchas

- After `ninja -C build install`, you **must** re-run `initdb` if the on-disk format changed (version mismatch errors from `pg_ctl start` indicate this).
- The `meson test` command automatically handles temporary installs and initdb for test clusters — you do not need a running server for regression/TAP tests.
- TAP tests require the `libipc-run-perl` Perl module.
- The `pgperlcritic` script uses git to find changed Perl files; it produces "No files to process" on a clean working tree.
