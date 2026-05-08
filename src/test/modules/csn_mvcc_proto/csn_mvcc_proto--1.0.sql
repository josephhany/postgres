/* src/test/modules/csn_mvcc_proto/csn_mvcc_proto--1.0.sql */

-- complain if script is sourced in psql, rather than via CREATE EXTENSION
\echo Use "CREATE EXTENSION csn_mvcc_proto" to load this file. \quit

CREATE FUNCTION csn_mvcc_proto_reset()
RETURNS pg_catalog.void
AS 'MODULE_PATHNAME' LANGUAGE C;

CREATE FUNCTION csn_mvcc_proto_assign()
RETURNS pg_catalog.int8
AS 'MODULE_PATHNAME' LANGUAGE C;

CREATE FUNCTION csn_mvcc_proto_commit_reserve()
RETURNS pg_catalog.int4
AS 'MODULE_PATHNAME' LANGUAGE C;

CREATE FUNCTION csn_mvcc_proto_commit_fill(slotno pg_catalog.int4,
										   xid pg_catalog.int8,
										   commit_lsn pg_catalog.int8)
RETURNS pg_catalog.void
AS 'MODULE_PATHNAME' LANGUAGE C;

CREATE FUNCTION csn_mvcc_proto_commit_begin(xid pg_catalog.int8,
											commit_lsn pg_catalog.int8)
RETURNS pg_catalog.int4
AS 'MODULE_PATHNAME' LANGUAGE C;

CREATE FUNCTION csn_mvcc_proto_commit_publish(slotno pg_catalog.int4,
											  advance pg_catalog.bool DEFAULT true)
RETURNS pg_catalog.int8
AS 'MODULE_PATHNAME' LANGUAGE C;

CREATE FUNCTION csn_mvcc_proto_advance_watermark()
RETURNS pg_catalog.int8
AS 'MODULE_PATHNAME' LANGUAGE C;

CREATE FUNCTION csn_mvcc_proto_abort(xid pg_catalog.int8)
RETURNS pg_catalog.void
AS 'MODULE_PATHNAME' LANGUAGE C;

CREATE FUNCTION csn_mvcc_proto_snapshot()
RETURNS pg_catalog.int8
AS 'MODULE_PATHNAME' LANGUAGE C;

CREATE FUNCTION csn_mvcc_proto_snapshot_after_internal_add()
RETURNS pg_catalog.int8
AS 'MODULE_PATHNAME' LANGUAGE C;

CREATE FUNCTION csn_mvcc_proto_last_assigned()
RETURNS pg_catalog.int8
AS 'MODULE_PATHNAME' LANGUAGE C;

CREATE FUNCTION csn_mvcc_proto_visible(xid pg_catalog.int8,
									   snapshot_id pg_catalog.int8)
RETURNS pg_catalog.text
AS 'MODULE_PATHNAME' LANGUAGE C;

CREATE FUNCTION csn_mvcc_proto_state()
RETURNS pg_catalog.text
AS 'MODULE_PATHNAME' LANGUAGE C;

CREATE FUNCTION csn_mvcc_proto_bench(iterations pg_catalog.int4,
									 active_window pg_catalog.int4)
RETURNS pg_catalog.text
AS 'MODULE_PATHNAME' LANGUAGE C;
