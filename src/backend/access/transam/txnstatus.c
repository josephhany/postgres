/*-------------------------------------------------------------------------
 *
 * txnstatus.c
 *	  Shared-memory transaction status store (prototype scaffolding).
 *
 * This is a deliberately simple fixed-size hash table keyed by top-level xid.
 * It is only used when csn_mvcc is enabled.
 *
 *-------------------------------------------------------------------------
 */
#include "postgres.h"

#include "access/txnstatus.h"
#include "common/hashfn.h"
#include "storage/shmem.h"
#include "storage/spin.h"

#define TXNSTATUS_SLOTS 16384

typedef struct TxnStatusSlot
{
	TransactionId xid;
	uint64		version;
	uint64		commit_csn;
	TxnStatusState state;
} TxnStatusSlot;

typedef struct TxnStatusShared
{
	slock_t		mutex;
	TxnStatusSlot slots[TXNSTATUS_SLOTS];
} TxnStatusShared;

static TxnStatusShared *txnstatus_shared = NULL;

static void TxnStatus_request(void *arg);
static void TxnStatus_init(void *arg);

const ShmemCallbacks TxnStatusShmemCallbacks = {
	.request_fn = TxnStatus_request,
	.init_fn = TxnStatus_init,
};

static void
TxnStatus_request(void *arg)
{
	ShmemRequestStruct(.name = "TxnStatus shared state",
					   .size = sizeof(TxnStatusShared),
					   .ptr = (void **) &txnstatus_shared);
}

static void
TxnStatus_init(void *arg)
{
	uint32		i;

	SpinLockInit(&txnstatus_shared->mutex);
	for (i = 0; i < TXNSTATUS_SLOTS; i++)
	{
		txnstatus_shared->slots[i].xid = InvalidTransactionId;
		txnstatus_shared->slots[i].version = 0;
		txnstatus_shared->slots[i].commit_csn = 0;
		txnstatus_shared->slots[i].state = TXN_UNINITIALIZED;
	}
}

static inline uint32
txnstatus_hash(TransactionId xid)
{
	return hash_uint32((uint32) xid);
}

static int
txnstatus_find_slot(TransactionId xid, bool create)
{
	uint32		start = txnstatus_hash(xid) % TXNSTATUS_SLOTS;
	uint32		i;
	int			first_free = -1;

	for (i = 0; i < TXNSTATUS_SLOTS; i++)
	{
		uint32		idx = (start + i) % TXNSTATUS_SLOTS;
		TxnStatusSlot *slot = &txnstatus_shared->slots[idx];

		if (!TransactionIdIsValid(slot->xid))
		{
			if (first_free < 0)
				first_free = (int) idx;
			break;
		}
		if (slot->xid == xid)
			return (int) idx;
	}

	if (create && first_free >= 0)
		return first_free;
	return -1;
}

void
TxnStatusStore_SetInProgress(FullTransactionId fxid)
{
	TransactionId xid = XidFromFullTransactionId(fxid);
	int			idx;
	TxnStatusSlot *slot;

	if (!TransactionIdIsValid(xid))
		return;

	SpinLockAcquire(&txnstatus_shared->mutex);
	idx = txnstatus_find_slot(xid, true);
	if (idx >= 0)
	{
		slot = &txnstatus_shared->slots[idx];
		slot->xid = xid;
		slot->version++;
		slot->state = TXN_INPROGRESS;
		slot->commit_csn = 0;
	}
	SpinLockRelease(&txnstatus_shared->mutex);
}

void
TxnStatusStore_SetCommitted(FullTransactionId fxid, uint64 commit_csn)
{
	TransactionId xid = XidFromFullTransactionId(fxid);
	int			idx;
	TxnStatusSlot *slot;

	if (!TransactionIdIsValid(xid))
		return;

	SpinLockAcquire(&txnstatus_shared->mutex);
	idx = txnstatus_find_slot(xid, true);
	if (idx >= 0)
	{
		slot = &txnstatus_shared->slots[idx];
		slot->xid = xid;
		slot->version++;
		slot->state = TXN_COMMITTED;
		slot->commit_csn = commit_csn;
	}
	SpinLockRelease(&txnstatus_shared->mutex);
}

void
TxnStatusStore_SetAborted(FullTransactionId fxid)
{
	TransactionId xid = XidFromFullTransactionId(fxid);
	int			idx;
	TxnStatusSlot *slot;

	if (!TransactionIdIsValid(xid))
		return;

	SpinLockAcquire(&txnstatus_shared->mutex);
	idx = txnstatus_find_slot(xid, true);
	if (idx >= 0)
	{
		slot = &txnstatus_shared->slots[idx];
		slot->xid = xid;
		slot->version++;
		slot->state = TXN_ABORTED;
		slot->commit_csn = 0;
	}
	SpinLockRelease(&txnstatus_shared->mutex);
}

bool
TxnStatusStore_Read(FullTransactionId fxid, TxnStatusEntry *entry)
{
	TransactionId xid = XidFromFullTransactionId(fxid);

	return TxnStatusStore_ReadXid(xid, entry);
}

bool
TxnStatusStore_ReadXid(TransactionId xid, TxnStatusEntry *entry)
{
	int			idx;
	TxnStatusSlot *slot;
	bool		found = false;

	if (!TransactionIdIsValid(xid))
		return false;

	SpinLockAcquire(&txnstatus_shared->mutex);
	idx = txnstatus_find_slot(xid, false);
	if (idx >= 0)
	{
		slot = &txnstatus_shared->slots[idx];
		entry->version = slot->version;
		entry->commit_csn = slot->commit_csn;
		entry->state = slot->state;
		found = true;
	}
	SpinLockRelease(&txnstatus_shared->mutex);

	return found;
}
