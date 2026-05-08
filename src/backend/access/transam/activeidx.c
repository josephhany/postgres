/*-------------------------------------------------------------------------
 *
 * activeidx.c
 *	  Prototype active transaction index for CSN-MVCC scaffolding.
 *
 * This is a simple fixed-size hash set keyed by top-level xid.
 *
 *-------------------------------------------------------------------------
 */
#include "postgres.h"

#include "access/activeidx.h"
#include "common/hashfn.h"
#include "storage/shmem.h"
#include "storage/spin.h"

#define ACTIVEIDX_SLOTS 16384
#define ACTIVEIDX_EMPTY 0
#define ACTIVEIDX_OCCUPIED 1
#define ACTIVEIDX_DELETED 2

typedef struct ActiveIndexSlot
{
	TransactionId xid;
	uint8		state;
} ActiveIndexSlot;

typedef struct ActiveIndexShared
{
	slock_t		mutex;
	uint64		count;
	ActiveIndexSlot slots[ACTIVEIDX_SLOTS];
} ActiveIndexShared;

static ActiveIndexShared *activeidx_shared = NULL;

static void ActiveIndex_request(void *arg);
static void ActiveIndex_init(void *arg);

const ShmemCallbacks ActiveIndexShmemCallbacks = {
	.request_fn = ActiveIndex_request,
	.init_fn = ActiveIndex_init,
};

static void
ActiveIndex_request(void *arg)
{
	ShmemRequestStruct(.name = "ActiveIndex shared state",
					   .size = sizeof(ActiveIndexShared),
					   .ptr = (void **) &activeidx_shared);
}

static void
ActiveIndex_init(void *arg)
{
	uint32		i;

	SpinLockInit(&activeidx_shared->mutex);
	activeidx_shared->count = 0;
	for (i = 0; i < ACTIVEIDX_SLOTS; i++)
	{
		activeidx_shared->slots[i].xid = InvalidTransactionId;
		activeidx_shared->slots[i].state = ACTIVEIDX_EMPTY;
	}
}

static inline uint32
activeidx_hash(TransactionId xid)
{
	return hash_uint32((uint32) xid);
}

static int
activeidx_find_slot(TransactionId xid, bool create)
{
	uint32		start = activeidx_hash(xid) % ACTIVEIDX_SLOTS;
	uint32		i;
	int			first_free = -1;
	int			first_deleted = -1;

	for (i = 0; i < ACTIVEIDX_SLOTS; i++)
	{
		uint32		idx = (start + i) % ACTIVEIDX_SLOTS;
		ActiveIndexSlot *slot = &activeidx_shared->slots[idx];

		if (slot->state == ACTIVEIDX_EMPTY)
		{
			if (first_free < 0)
				first_free = (int) idx;
			break;
		}
		if (slot->state == ACTIVEIDX_DELETED)
		{
			if (first_deleted < 0)
				first_deleted = (int) idx;
			continue;
		}
		if (slot->state == ACTIVEIDX_OCCUPIED && slot->xid == xid)
			return (int) idx;
	}

	if (create && first_deleted >= 0)
		return first_deleted;
	if (create && first_free >= 0)
		return first_free;
	return -1;
}

void
ActiveIndexInsert(FullTransactionId fxid)
{
	TransactionId xid = XidFromFullTransactionId(fxid);
	int			idx;
	ActiveIndexSlot *slot;

	if (!TransactionIdIsValid(xid))
		return;

	SpinLockAcquire(&activeidx_shared->mutex);
	idx = activeidx_find_slot(xid, true);
	if (idx >= 0)
	{
		slot = &activeidx_shared->slots[idx];
		if (slot->state != ACTIVEIDX_OCCUPIED)
		{
			slot->xid = xid;
			slot->state = ACTIVEIDX_OCCUPIED;
			activeidx_shared->count++;
		}
	}
	SpinLockRelease(&activeidx_shared->mutex);
}

void
ActiveIndexRemove(FullTransactionId fxid)
{
	TransactionId xid = XidFromFullTransactionId(fxid);
	uint32		start;
	uint32		i;

	if (!TransactionIdIsValid(xid))
		return;

	SpinLockAcquire(&activeidx_shared->mutex);
	start = activeidx_hash(xid) % ACTIVEIDX_SLOTS;
	for (i = 0; i < ACTIVEIDX_SLOTS; i++)
	{
		uint32		idx = (start + i) % ACTIVEIDX_SLOTS;
		ActiveIndexSlot *slot = &activeidx_shared->slots[idx];

		if (slot->state == ACTIVEIDX_EMPTY)
			break;
		if (slot->state == ACTIVEIDX_OCCUPIED && slot->xid == xid)
		{
			slot->xid = InvalidTransactionId;
			slot->state = ACTIVEIDX_DELETED;
			if (activeidx_shared->count > 0)
				activeidx_shared->count--;
			break;
		}
	}
	SpinLockRelease(&activeidx_shared->mutex);
}

bool
ActiveIndexContains(FullTransactionId fxid)
{
	TransactionId xid = XidFromFullTransactionId(fxid);
	uint32		start;
	uint32		i;
	bool		found = false;

	if (!TransactionIdIsValid(xid))
		return false;

	SpinLockAcquire(&activeidx_shared->mutex);
	start = activeidx_hash(xid) % ACTIVEIDX_SLOTS;
	for (i = 0; i < ACTIVEIDX_SLOTS; i++)
	{
		uint32		idx = (start + i) % ACTIVEIDX_SLOTS;
		ActiveIndexSlot *slot = &activeidx_shared->slots[idx];

		if (slot->state == ACTIVEIDX_EMPTY)
			break;
		if (slot->state == ACTIVEIDX_OCCUPIED && slot->xid == xid)
		{
			found = true;
			break;
		}
	}
	SpinLockRelease(&activeidx_shared->mutex);
	return found;
}

uint64
ActiveIndexCount(void)
{
	uint64		count;

	SpinLockAcquire(&activeidx_shared->mutex);
	count = activeidx_shared->count;
	SpinLockRelease(&activeidx_shared->mutex);
	return count;
}

uint32
ActiveIndexCopy(TransactionId *xids, uint32 max_xids,
				TransactionId *xmin, TransactionId *xmax)
{
	uint32		i;
	uint32		count = 0;
	TransactionId local_xmin = InvalidTransactionId;
	TransactionId local_xmax = InvalidTransactionId;

	SpinLockAcquire(&activeidx_shared->mutex);
	for (i = 0; i < ACTIVEIDX_SLOTS; i++)
	{
		ActiveIndexSlot *slot = &activeidx_shared->slots[i];
		TransactionId xid;

		if (slot->state != ACTIVEIDX_OCCUPIED)
			continue;

		xid = slot->xid;
		if (!TransactionIdIsValid(local_xmin) ||
			NormalTransactionIdPrecedes(xid, local_xmin))
			local_xmin = xid;
		if (!TransactionIdIsValid(local_xmax) ||
			NormalTransactionIdPrecedes(local_xmax, xid))
			local_xmax = xid;

		if (count < max_xids)
			xids[count] = xid;
		count++;
	}
	SpinLockRelease(&activeidx_shared->mutex);

	if (xmin)
		*xmin = local_xmin;
	if (xmax)
	{
		if (TransactionIdIsValid(local_xmax))
		{
			TransactionId tmp = local_xmax;

			TransactionIdAdvance(tmp);
			*xmax = tmp;
		}
		else
			*xmax = InvalidTransactionId;
	}

	return count;
}
