#ifndef CSN_H
#define CSN_H

#include "c.h"
#include "access/transam.h"
#include "access/xlogdefs.h"
#include "storage/shmem.h"

/*
 * Public CSN type for experimental CSN-MVCC scaffolding.
 * This is intentionally LSN-width for future L1b wiring.
 */
typedef uint64 CSN;

/* GUC: disabled by default, no behavior changes unless explicitly used. */
extern PGDLLIMPORT bool csn_mvcc;
extern PGDLLIMPORT bool csn_mvcc_verify;
extern PGDLLIMPORT bool csn_mvcc_take_snapshot;
extern PGDLLIMPORT bool csn_mvcc_take_visibility;

/* Shared-memory lifecycle. */
extern PGDLLIMPORT const ShmemCallbacks CSNShmemCallbacks;

/* Publication sequence and watermark primitives. */
extern uint64 PublishSeq_Read(void);
extern void PublishBegin(void);
extern void PublishEnd(void);

extern CSN GlobalPublishedCSN_Read(void);
extern void GlobalPublishedCSN_Advance(CSN new_csn);
extern CSN CSNAllocateInLock(void);

/* Transaction-path hooks (currently scaffolding only). */
extern void CSNNotifyAssignXid(FullTransactionId fxid, bool is_subxact);
extern void CSNNotifyCommit(FullTransactionId fxid, XLogRecPtr commit_lsn);
extern void CSNNotifyAbort(FullTransactionId fxid);

#endif							/* CSN_H */
