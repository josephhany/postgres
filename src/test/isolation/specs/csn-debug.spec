setup
{
    CREATE TABLE csn_debug_t (id int primary key, v int);
    INSERT INTO csn_debug_t VALUES (1, 10);
}

teardown
{
    DROP TABLE csn_debug_t;
}

session s1
step s1_begin { BEGIN; }
step s1_snapshot_state {
    SELECT pg_csn_snapshot_state() IS NOT NULL AS has_state;
}
step s1_compare_state {
    SELECT pg_csn_snapshot_compare_state() IS NOT NULL AS has_state;
}
step s1_read { SELECT * FROM csn_debug_t ORDER BY id; }
step s1_commit { COMMIT; }

session s2
step s2_begin { BEGIN; }
step s2_update { UPDATE csn_debug_t SET v = v + 1 WHERE id = 1; }
step s2_commit { COMMIT; }
step s2_compare_state {
    SELECT pg_csn_snapshot_compare_state() IS NOT NULL AS has_state;
}

permutation s1_begin s1_compare_state s1_snapshot_state s1_read s1_commit
permutation s1_begin s2_begin s2_update s1_compare_state s2_compare_state s2_commit s1_read s1_commit
