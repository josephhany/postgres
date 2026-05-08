/*-------------------------------------------------------------------------
 *
 * csn.c
 *	  CSN-MVCC scaffolding primitives.
 *
 * This file intentionally contains only foundational infrastructure:
 * - feature flag (GUC variable storage),
 * - shared atomics for publication sequencing,
 * - minimal publish begin/end protocol.
 *
 * No visibility/commit semantics are changed yet.
 *
 *-------------------------------------------------------------------------
 */
#include "postgres.h"

#include "access/activeidx.h"
#include "access/csn.h"
#include "access/txnstatus.h"
#include "port/atomics.h"
#include "storage/barrier.h"
#include "storage/spin.h"
#include "storage/shmem.h"

typedef struct CSNShared
{
	slock_t		publish_mutex;
	pg_atomic_uint64 publish_seq;
	pg_atomic_uint64 published_csn;
	pg_atomic_uint64 next_csn;
} CSNShared;

/* GUC variables */
bool		csn_mvcc = false;
bool		csn_mvcc_verify = false;
bool		csn_mvcc_take_snapshot = false;
bool		csn_mvcc_take_visibility = false;

static CSNShared *csn_shared = NULL;

static void CSN_request(void *arg);
static void CSN_init(void *arg);

const ShmemCallbacks CSNShmemCallbacks = {
	.request_fn = CSN_request,
	.init_fn = CSN_init,
};

static void
CSN_request(void *arg)
{
	ShmemRequestStruct(.name = "CSN shared state",
					   .size = sizeof(CSNShared),
					   .ptr = (void **) &csn_shared);
}

static void
CSN_init(void *arg)
{
	SpinLockInit(&csn_shared->publish_mutex);
	pg_atomic_init_u64(&csn_shared->publish_seq, 0);
	pg_atomic_init_u64(&csn_shared->published_csn, 0);
	pg_atomic_init_u64(&csn_shared->next_csn, 1);
}

static void
CSNVerifyTransition(FullTransactionId fxid, TxnStatusState expect_state)
{
	TxnStatusEntry entry;
	TransactionId xid = XidFromFullTransactionId(fxid);

	if (!csn_mvcc_verify || !TransactionIdIsValid(xid))
		return;

	if (!TxnStatusStore_ReadXid(xid, &entry))
		elog(WARNING, "csn_mvcc_verify: xid %u missing from TxnStatusStore", xid);
	else if (entry.state != expect_state)
		elog(WARNING, "csn_mvcc_verify: xid %u state mismatch got=%d expected=%d",
			 xid, (int) entry.state, (int) expect_state);
}

uint64
PublishSeq_Read(void)
{
	return pg_atomic_read_u64(&csn_shared->publish_seq);
}

void
PublishBegin(void)
{
	Assert(csn_shared != NULL);

	SpinLockAcquire(&csn_shared->publish_mutex);
	pg_atomic_fetch_add_u64(&csn_shared->publish_seq, 1);	/* odd */
	pg_write_barrier();
}

void
PublishEnd(void)
{
	Assert(csn_shared != NULL);

	pg_write_barrier();
	pg_atomic_fetch_add_u64(&csn_shared->publish_seq, 1);	/* even */
	SpinLockRelease(&csn_shared->publish_mutex);
}

CSN
GlobalPublishedCSN_Read(void)
{
	Assert(csn_shared != NULL);
	return pg_atomic_read_u64(&csn_shared->published_csn);
}

void
GlobalPublishedCSN_Advance(CSN new_csn)
{
	uint64		cur;

	Assert(csn_shared != NULL);

	while ((cur = pg_atomic_read_u64(&csn_shared->published_csn)) < new_csn)
	{
		if (pg_atomic_compare_exchange_u64(&csn_shared->published_csn, &cur,
										   new_csn))
			break;
	}
}

CSN
CSNAllocateInLock(void)
{
	Assert(csn_shared != NULL);
	return pg_atomic_fetch_add_u64(&csn_shared->next_csn, 1);
}

void
CSNNotifyAssignXid(FullTransactionId fxid, bool is_subxact)
{
	if (!csn_mvcc)
		return;

	if (!is_subxact)
	{
		ActiveIndexInsert(fxid);
		TxnStatusStore_SetInProgress(fxid);
		CSNVerifyTransition(fxid, TXN_INPROGRESS);
	}
}

void
CSNNotifyCommit(FullTransactionId fxid, XLogRecPtr commit_lsn)
{
	if (!csn_mvcc)
		return;

	TxnStatusStore_SetCommitted(fxid, (uint64) commit_lsn);
	ActiveIndexRemove(fxid);
	CSNVerifyTransition(fxid, TXN_COMMITTED);
	GlobalPublishedCSN_Advance((CSN) commit_lsn);
}

void
CSNNotifyAbort(FullTransactionId fxid)
{
	if (!csn_mvcc)
		return;

	TxnStatusStore_SetAborted(fxid);
	ActiveIndexRemove(fxid);
	CSNVerifyTransition(fxid, TXN_ABORTED);
}
