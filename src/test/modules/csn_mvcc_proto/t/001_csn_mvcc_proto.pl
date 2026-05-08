# Copyright (c) 2026, PostgreSQL Global Development Group

use strict;
use warnings FATAL => 'all';

use PostgreSQL::Test::Cluster;
use PostgreSQL::Test::Utils;
use Test::More;

my $node = PostgreSQL::Test::Cluster->new('main');
$node->init;
$node->append_conf('postgresql.conf',
	"shared_preload_libraries = 'csn_mvcc_proto'");
$node->start;

$node->safe_psql('postgres', 'CREATE EXTENSION csn_mvcc_proto');

my $early_visibility = $node->safe_psql(
	'postgres', qq{
	SELECT csn_mvcc_proto_reset();
	SELECT csn_mvcc_proto_assign();
	SELECT csn_mvcc_proto_commit_begin(3, 100);
	SELECT csn_mvcc_proto_snapshot();
	SELECT csn_mvcc_proto_visible(3, 1);
});
like($early_visibility, qr/XS_INPROGRESS$/,
	'pre-published committed xid remains hidden by active set');

my $lag_visibility = $node->safe_psql(
	'postgres', qq{
	SELECT csn_mvcc_proto_commit_publish(0, false);
	SELECT csn_mvcc_proto_snapshot();
	SELECT csn_mvcc_proto_visible(3, 2);
});
like($lag_visibility, qr/XS_FUTURE$/,
	'active-set removal before watermark advance is conservative-safe');

my $prefix_visibility = $node->safe_psql(
	'postgres', qq{
	SELECT csn_mvcc_proto_reset();
	SELECT csn_mvcc_proto_assign();
	SELECT csn_mvcc_proto_assign();
	SELECT csn_mvcc_proto_commit_begin(3, 100);
	SELECT csn_mvcc_proto_commit_begin(4, 90);
	SELECT csn_mvcc_proto_commit_publish(0, true);
	SELECT csn_mvcc_proto_snapshot();
	SELECT csn_mvcc_proto_visible(3, 1);
});
like($prefix_visibility, qr/XS_FUTURE$/,
	'watermark does not expose higher LSN before lower uninstalled LSN');

my $abort_state = $node->safe_psql(
	'postgres', qq{
	SELECT csn_mvcc_proto_reset();
	SELECT csn_mvcc_proto_assign();
	SELECT csn_mvcc_proto_abort(3);
	SELECT csn_mvcc_proto_advance_watermark();
	SELECT csn_mvcc_proto_state();
});
like($abort_state, qr/published_csn=0 .* ring_slots=0 .* aborts=1$/,
	'abort path stays out of the pending ring and leaves watermark unchanged');

my $add_visibility = $node->safe_psql(
	'postgres', qq{
	SELECT csn_mvcc_proto_reset();
	SELECT csn_mvcc_proto_snapshot_after_internal_add();
	SELECT csn_mvcc_proto_visible(csn_mvcc_proto_last_assigned(), 1);
});
like($add_visibility, qr/XS_INPROGRESS$/,
	'ADD observed after CSN read remains invisible to the snapshot');

my $bench = $node->safe_psql(
	'postgres',
	'SELECT csn_mvcc_proto_bench(300, 8);');
like($bench, qr/iterations=300 active_window=8 committed=300 elapsed_us=\d+ commits_per_sec=\d+\.\d+/,
	'prototype microbenchmark completed');
diag("csn_mvcc_proto_bench: $bench");

$node->pgbench(
	'--no-vacuum --client=1 --transactions=20',
	0,
	[],
	[],
	'pgbench smoke test against csn_mvcc_proto_bench',
	{
		'csn_mvcc_proto.pgb' => "SELECT csn_mvcc_proto_bench(50, 8);\n"
	});

$node->stop;
done_testing();
