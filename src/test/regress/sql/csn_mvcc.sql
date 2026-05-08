-- csn_mvcc debug SQL surface tests

-- Function exists and is safe when CSN MVCC is disabled (default).
SELECT pg_csn_status(coalesce(pg_current_xact_id_if_assigned(), pg_current_xact_id())) IS NULL;

-- Snapshot debug helpers should be callable and return stable shape.
SELECT regexp_replace(pg_csn_snapshot_state(),
                      'csn=[0-9]+ active=[0-9]+ xmin=[0-9]+ xmax=[0-9]+ xcnt=[0-9]+',
                      'csn=<n> active=<n> xmin=<n> xmax=<n> xcnt=<n>');

SELECT regexp_replace(pg_csn_snapshot_compare_state(),
                      'legacy\{xmin=[0-9]+ xmax=[0-9]+ xcnt=[0-9]+\} csn\{taken=(true|false) csn=[0-9]+ active=[0-9]+ xmin=[0-9]+ xmax=[0-9]+ xcnt=[0-9]+\}',
                      'legacy{xmin=<n> xmax=<n> xcnt=<n>} csn{taken=<b> csn=<n> active=<n> xmin=<n> xmax=<n> xcnt=<n>}');
