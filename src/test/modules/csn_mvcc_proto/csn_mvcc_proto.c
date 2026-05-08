/*-------------------------------------------------------------------------
 *
 * csn_mvcc_proto.c
 *		Shared-memory prototype for CSN-as-LSN MVCC publication rules.
 *
 * This module exercises the synchronization and visibility rules from the
 * CSN MVCC mini-spec (v10) inside a live PostgreSQL backend.  It prototypes:
 *
 * - Eager ActiveIndex ADD at AssignTransactionId (spec S4, Bug 13 fix)
 * - Pending-ring with commit_lsn_valid flag (spec S4, Bug 14 fix)
 * - AdvanceWatermark outside PublishLock (spec S4, Issue 15 fix)
 * - Watermark-by-prefix rule (spec S4, corrected v8)
 * - Abort-out-of-ring (spec S4, v10 Issue 19)
 * - Conservative-safety for out-of-lock watermark (spec C12, v10 Issue 20)
 * - Conservative-safety for ADD-out-of-seqlock (spec C21, v10 Issue 21)
 * - Minimal publish critical section: seqlock + swap + install (spec C11)
 * - Seqlock-gated snapshot acquisition (spec S5)
 * - Per-slot generation visibility reads (spec S5)
 * - Release-rebuild-reacquire pattern for base-version staleness (spec S4)
 *
 * Portions Copyright (c) 1996-2026, PostgreSQL Global Development Group
 *
 * IDENTIFICATION
 *		src/test/modules/csn_mvcc_proto/csn_mvcc_proto.c
 *
 *-------------------------------------------------------------------------
 */

#include "postgres.h"

#include "fmgr.h"
#include "lib/stringinfo.h"
#include "portability/instr_time.h"
#include "storage/barrier.h"
#include "storage/lwlock.h"
#include "storage/shmem.h"
#include "utils/builtins.h"

PG_MODULE_MAGIC;

#define CSN_PROTO_MAX_XACTS		1024
#define CSN_PROTO_MAX_ACTIVE	16
#define CSN_PROTO_MAX_VERSIONS	1024
#define CSN_PROTO_MAX_RING		1024
#define CSN_PROTO_MAX_SNAPSHOTS 128

typedef enum CsnProtoTxnState
{
	CSN_PROTO_TXN_UNINITIALIZED = 0,
	CSN_PROTO_TXN_INPROGRESS,
	CSN_PROTO_TXN_COMMITTED,
	CSN_PROTO_TXN_ABORTED
} CsnProtoTxnState;

typedef struct CsnProtoTxn
{
	uint64		xid;
	uint64		commit_lsn;
	CsnProtoTxnState state;
	uint64		slot_gen;
} CsnProtoTxn;

typedef struct CsnProtoPendingSlot
{
	bool		used;
	bool		commit_lsn_valid;
	bool		installed;
	uint64		xid;
	uint64		commit_lsn;
} CsnProtoPendingSlot;

typedef struct CsnProtoActiveVersion
{
	bool		used;
	uint64		id;
	int			nxids;
	uint64		xids[CSN_PROTO_MAX_ACTIVE];
	uint64		xmin_cache;
	uint64		xmax_cache;
} CsnProtoActiveVersion;

typedef struct CsnProtoSnapshot
{
	bool		used;
	uint64		id;
	uint64		snapshot_csn;
	int			version_slot;
	uint64		version_id;
} CsnProtoSnapshot;

typedef struct CsnProtoState
{
	bool		initialized;
	LWLock		lock;

	uint64		next_xid;
	uint64		published_csn;
	uint64		publish_seq;
	uint64		next_version_id;
	uint64		next_snapshot_id;
	uint64		last_assigned_xid;
	int			current_version_slot;
	int			ring_next;
	uint64		published_commits;
	uint64		published_aborts;

	CsnProtoTxn txns[CSN_PROTO_MAX_XACTS];
	CsnProtoPendingSlot ring[CSN_PROTO_MAX_RING];
	CsnProtoActiveVersion versions[CSN_PROTO_MAX_VERSIONS];
	CsnProtoSnapshot snapshots[CSN_PROTO_MAX_SNAPSHOTS];
} CsnProtoState;

static CsnProtoState *CsnProto;

static void csn_proto_request(void *arg);
static void csn_proto_init(void *arg);
static void csn_proto_attach(void *arg);

static const ShmemCallbacks CsnProtoCallbacks = {
	.flags = SHMEM_CALLBACKS_ALLOW_AFTER_STARTUP,
	.request_fn = csn_proto_request,
	.init_fn = csn_proto_init,
	.attach_fn = csn_proto_attach,
};

static void
csn_proto_request(void *arg)
{
	ShmemRequestStruct(.name = "csn_mvcc_proto state",
					   .size = sizeof(CsnProtoState),
					   .ptr = (void **) &CsnProto);
}

static void
csn_proto_reset_locked(void)
{
	memset(CsnProto->txns, 0, sizeof(CsnProto->txns));
	memset(CsnProto->ring, 0, sizeof(CsnProto->ring));
	memset(CsnProto->versions, 0, sizeof(CsnProto->versions));
	memset(CsnProto->snapshots, 0, sizeof(CsnProto->snapshots));

	CsnProto->next_xid = 3;
	CsnProto->published_csn = 0;
	CsnProto->publish_seq = 0;
	CsnProto->next_version_id = 2;
	CsnProto->next_snapshot_id = 1;
	CsnProto->last_assigned_xid = 0;
	CsnProto->current_version_slot = 0;
	CsnProto->ring_next = 0;
	CsnProto->published_commits = 0;
	CsnProto->published_aborts = 0;

	CsnProto->versions[0].used = true;
	CsnProto->versions[0].id = 1;
	CsnProto->versions[0].nxids = 0;
	CsnProto->versions[0].xmin_cache = CsnProto->next_xid;
	CsnProto->versions[0].xmax_cache = CsnProto->next_xid;
}

static void
csn_proto_init(void *arg)
{
	LWLockInitialize(&CsnProto->lock, LWLockNewTrancheId("csn_mvcc_proto"));
	csn_proto_reset_locked();
	CsnProto->initialized = true;
}

static void
csn_proto_attach(void *arg)
{
	if (!CsnProto->initialized)
		elog(ERROR, "csn_mvcc_proto shared state is not initialized");
}

void
_PG_init(void)
{
	RegisterShmemCallbacks(&CsnProtoCallbacks);
}

static void
csn_proto_ensure_attached(void)
{
	if (CsnProto == NULL || !CsnProto->initialized)
		elog(ERROR, "csn_mvcc_proto shared state is not attached");
}

static int
csn_proto_find_free_version_locked(void)
{
	for (int i = 0; i < CSN_PROTO_MAX_VERSIONS; i++)
	{
		if (!CsnProto->versions[i].used)
			return i;
	}

	elog(ERROR, "out of CSN prototype active versions; reset the prototype");
	pg_unreachable();
}

static void
csn_proto_compute_version_bounds(CsnProtoActiveVersion *av)
{
	if (av->nxids == 0)
		av->xmin_cache = CsnProto->next_xid;
	else
		av->xmin_cache = av->xids[0];

	av->xmax_cache = CsnProto->next_xid;
}

static bool
csn_proto_version_contains(const CsnProtoActiveVersion *av, uint64 xid)
{
	for (int i = 0; i < av->nxids; i++)
	{
		if (av->xids[i] == xid)
			return true;
	}

	return false;
}

/*
 * Build a new ActiveIndexVersion with xid added or removed.
 * Returns the new version slot index.  Does NOT swap current_version_slot;
 * the caller is responsible for installing the version at the appropriate
 * point (inside or outside the publish critical section).
 * Caller must hold CsnProto->lock.
 */
static int
csn_proto_build_version(uint64 xid, bool add)
{
	CsnProtoActiveVersion *old_av;
	CsnProtoActiveVersion *new_av;
	int			new_slot;
	int			dst = 0;

	old_av = &CsnProto->versions[CsnProto->current_version_slot];
	new_slot = csn_proto_find_free_version_locked();
	new_av = &CsnProto->versions[new_slot];

	new_av->used = true;
	new_av->id = CsnProto->next_version_id++;
	new_av->nxids = 0;

	if (add)
	{
		if (old_av->nxids >= CSN_PROTO_MAX_ACTIVE)
			elog(ERROR, "too many active prototype xids");

		for (int i = 0; i < old_av->nxids; i++)
			new_av->xids[dst++] = old_av->xids[i];

		if (!csn_proto_version_contains(old_av, xid))
			new_av->xids[dst++] = xid;
	}
	else
	{
		for (int i = 0; i < old_av->nxids; i++)
		{
			if (old_av->xids[i] != xid)
				new_av->xids[dst++] = old_av->xids[i];
		}
	}

	new_av->nxids = dst;
	csn_proto_compute_version_bounds(new_av);
	return new_slot;
}

static CsnProtoTxn *
csn_proto_txn_locked(uint64 xid)
{
	if (xid == 0 || xid >= CSN_PROTO_MAX_XACTS)
		elog(ERROR, "prototype xid " UINT64_FORMAT " out of range", xid);

	return &CsnProto->txns[xid];
}

/*
 * Assign a new transaction ID (spec S4: AssignTransactionId with eager ADD).
 *
 * Sets TxnStatusStore to INPROGRESS with per-slot generation, then builds a
 * new ActiveIndexVersion with the xid added and installs it.  In production
 * this is a CAS-loop on current_active_version under XidGenLock (not
 * PublishLock); here we use the single prototype lock.
 */
static uint64
csn_proto_assign_locked(void)
{
	CsnProtoTxn *txn;
	uint64		xid = CsnProto->next_xid++;
	int			new_slot;

	if (xid >= CSN_PROTO_MAX_XACTS)
		elog(ERROR, "out of CSN prototype xids; reset the prototype");

	txn = &CsnProto->txns[xid];
	txn->slot_gen++;
	txn->xid = xid;
	txn->commit_lsn = 0;
	txn->state = CSN_PROTO_TXN_INPROGRESS;
	pg_write_barrier();
	txn->slot_gen++;

	new_slot = csn_proto_build_version(xid, true);
	CsnProto->current_version_slot = new_slot;
	CsnProto->last_assigned_xid = xid;

	return xid;
}

static uint64
csn_proto_snapshot_locked(uint64 snapshot_csn, int version_slot)
{
	CsnProtoSnapshot *snap;
	uint64		snapid = CsnProto->next_snapshot_id++;

	if (snapid >= CSN_PROTO_MAX_SNAPSHOTS)
		elog(ERROR, "out of CSN prototype snapshots; reset the prototype");

	snap = &CsnProto->snapshots[snapid];
	snap->used = true;
	snap->id = snapid;
	snap->snapshot_csn = snapshot_csn;
	snap->version_slot = version_slot;
	snap->version_id = CsnProto->versions[version_slot].id;

	return snapid;
}

/*
 * AdvanceWatermark (spec S4 watermark-by-prefix rule).
 *
 * GlobalPublishedCSN := max{ L : every commit with commit_lsn <= L in the
 * ring has been installed }.  Slots with !commit_lsn_valid block the walk
 * (Bug 14 fix in v9).  In production this runs outside PublishLock with
 * monotonic CAS on GlobalPublishedCSN; here we use the prototype lock for
 * shared-memory coordination, but call this AFTER the publish critical
 * section to match the spec's structural separation (Issue 15 fix in v9).
 */
static uint64
csn_proto_advance_watermark_locked(void)
{
	uint64		min_uninstalled = PG_UINT64_MAX;
	uint64		max_installed = CsnProto->published_csn;
	uint64		new_wm;

	for (int i = 0; i < CsnProto->ring_next; i++)
	{
		CsnProtoPendingSlot *slot = &CsnProto->ring[i];

		if (!slot->used || !slot->commit_lsn_valid)
			break;

		pg_read_barrier();

		if (slot->installed)
			max_installed = Max(max_installed, slot->commit_lsn);
		else
			min_uninstalled = Min(min_uninstalled, slot->commit_lsn);
	}

	if (min_uninstalled == PG_UINT64_MAX)
		new_wm = max_installed;
	else if (min_uninstalled == 0)
		new_wm = 0;
	else
		new_wm = Min(max_installed, min_uninstalled - 1);

	if (new_wm > CsnProto->published_csn)
		CsnProto->published_csn = new_wm;

	return CsnProto->published_csn;
}

static int
csn_proto_reserve_slot_locked(void)
{
	int			slotno = CsnProto->ring_next++;
	CsnProtoPendingSlot *slot;

	if (slotno >= CSN_PROTO_MAX_RING)
		elog(ERROR, "out of CSN prototype pending-ring slots; reset the prototype");

	slot = &CsnProto->ring[slotno];
	memset(slot, 0, sizeof(*slot));
	slot->used = true;

	return slotno;
}

/*
 * Fill a pending-ring slot and set TxnStatusStore committed.
 *
 * Phase 1 (spec S4): fill ring slot with commit_lsn under a write barrier
 * so AdvanceWatermark concurrent walkers never observe commit_lsn_valid
 * with stale commit_lsn.
 *
 * Phase 2a (spec S4): set TxnStatusStore to COMMITTED using per-slot
 * generation counter so visibility readers can detect torn reads.
 */
static void
csn_proto_fill_slot_locked(int slotno, uint64 xid, uint64 commit_lsn)
{
	CsnProtoPendingSlot *slot;
	CsnProtoTxn *txn;

	if (slotno < 0 || slotno >= CsnProto->ring_next)
		elog(ERROR, "invalid prototype pending-ring slot %d", slotno);

	slot = &CsnProto->ring[slotno];
	if (!slot->used)
		elog(ERROR, "prototype pending-ring slot %d is not reserved", slotno);
	if (slot->commit_lsn_valid)
		elog(ERROR, "prototype pending-ring slot %d is already filled", slotno);

	txn = csn_proto_txn_locked(xid);
	if (txn->state != CSN_PROTO_TXN_INPROGRESS)
		elog(ERROR, "prototype xid " UINT64_FORMAT " is not in progress", xid);

	/* Phase 1: fill ring slot. */
	slot->xid = xid;
	slot->commit_lsn = commit_lsn;
	pg_write_barrier();
	slot->commit_lsn_valid = true;

	/* Phase 2a: TxnStatusStore_SetCommitted with per-slot generation. */
	txn->slot_gen++;
	txn->commit_lsn = commit_lsn;
	txn->state = CSN_PROTO_TXN_COMMITTED;
	pg_write_barrier();
	txn->slot_gen++;
}

/* ======================== SQL functions ======================== */

PG_FUNCTION_INFO_V1(csn_mvcc_proto_reset);
Datum
csn_mvcc_proto_reset(PG_FUNCTION_ARGS)
{
	csn_proto_ensure_attached();
	LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
	csn_proto_reset_locked();
	LWLockRelease(&CsnProto->lock);

	PG_RETURN_VOID();
}

PG_FUNCTION_INFO_V1(csn_mvcc_proto_assign);
Datum
csn_mvcc_proto_assign(PG_FUNCTION_ARGS)
{
	uint64		xid;

	csn_proto_ensure_attached();
	LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
	xid = csn_proto_assign_locked();
	LWLockRelease(&CsnProto->lock);

	PG_RETURN_INT64((int64) xid);
}

PG_FUNCTION_INFO_V1(csn_mvcc_proto_commit_reserve);
Datum
csn_mvcc_proto_commit_reserve(PG_FUNCTION_ARGS)
{
	int			slotno;

	csn_proto_ensure_attached();
	LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
	slotno = csn_proto_reserve_slot_locked();
	LWLockRelease(&CsnProto->lock);

	PG_RETURN_INT32(slotno);
}

PG_FUNCTION_INFO_V1(csn_mvcc_proto_commit_fill);
Datum
csn_mvcc_proto_commit_fill(PG_FUNCTION_ARGS)
{
	int32		slotno = PG_GETARG_INT32(0);
	uint64		xid = (uint64) PG_GETARG_INT64(1);
	uint64		commit_lsn = (uint64) PG_GETARG_INT64(2);

	csn_proto_ensure_attached();
	LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
	csn_proto_fill_slot_locked(slotno, xid, commit_lsn);
	LWLockRelease(&CsnProto->lock);

	PG_RETURN_VOID();
}

PG_FUNCTION_INFO_V1(csn_mvcc_proto_commit_begin);
Datum
csn_mvcc_proto_commit_begin(PG_FUNCTION_ARGS)
{
	uint64		xid = (uint64) PG_GETARG_INT64(0);
	uint64		commit_lsn = (uint64) PG_GETARG_INT64(1);
	int			slotno;

	csn_proto_ensure_attached();
	LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
	slotno = csn_proto_reserve_slot_locked();
	csn_proto_fill_slot_locked(slotno, xid, commit_lsn);
	LWLockRelease(&CsnProto->lock);

	PG_RETURN_INT32(slotno);
}

/*
 * Publish a committed transaction.
 *
 * Phase 2a (pre-build): Build ActiveIndexVersion with xid removed.
 * In production this is Phase 2a work done outside PublishLock, overlapped
 * with XLogFlush.
 *
 * Phase 3 (PublishCommit_Minimal): Under PublishLock the critical section
 * contains only: seqlock odd, active-version pointer swap, slot install
 * marker, seqlock even.  If the base version changed during pre-build, we
 * use the release-rebuild-reacquire pattern from the spec.
 *
 * Phase 4 (AdvanceWatermark): Runs AFTER releasing PublishLock (Issue 15
 * fix in v9).  In production this is lock-free with monotonic CAS on
 * GlobalPublishedCSN; here we use a separate lock acquisition.
 */
PG_FUNCTION_INFO_V1(csn_mvcc_proto_commit_publish);
Datum
csn_mvcc_proto_commit_publish(PG_FUNCTION_ARGS)
{
	int32		slotno = PG_GETARG_INT32(0);
	bool		advance = PG_GETARG_BOOL(1);
	uint64		watermark;
	CsnProtoPendingSlot *slot;
	uint64		pub_xid;
	int			new_version_slot;
	int			expected_base;

	csn_proto_ensure_attached();

	/* Validate slot and capture xid for version build. */
	LWLockAcquire(&CsnProto->lock, LW_SHARED);
	if (slotno < 0 || slotno >= CsnProto->ring_next)
		elog(ERROR, "invalid prototype pending-ring slot %d", slotno);
	slot = &CsnProto->ring[slotno];
	if (!slot->used || !slot->commit_lsn_valid)
		elog(ERROR, "prototype pending-ring slot %d is not filled", slotno);
	pub_xid = slot->xid;
	if (slot->installed)
	{
		watermark = CsnProto->published_csn;
		LWLockRelease(&CsnProto->lock);
		goto maybe_advance;
	}
	LWLockRelease(&CsnProto->lock);

	/*
	 * Phase 2a pre-build: Build ActiveIndexVersion with xid removed.  The
	 * version is built outside the publish critical section; we use a brief
	 * lock acquisition for shared-memory coordination (in production this
	 * would be lock-free via immutable version objects).
	 */
	LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
	expected_base = CsnProto->current_version_slot;
	new_version_slot = csn_proto_build_version(pub_xid, false);
	LWLockRelease(&CsnProto->lock);

	/*
	 * Phase 3: Minimal critical section (spec S4 PublishCommit_Minimal).
	 * Contains only: seqlock odd, active-version swap, slot install marker,
	 * seqlock even.  If base version changed, release-rebuild-reacquire.
	 */
retry:
	LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);

	if (CsnProto->current_version_slot != expected_base)
	{
		/*
		 * Release-rebuild-reacquire (spec S4): base changed under us.
		 * Free stale version, rebuild against new base, and retry.
		 */
		CsnProto->versions[new_version_slot].used = false;
		LWLockRelease(&CsnProto->lock);

		LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
		expected_base = CsnProto->current_version_slot;
		new_version_slot = csn_proto_build_version(pub_xid, false);
		LWLockRelease(&CsnProto->lock);
		goto retry;
	}

	CsnProto->publish_seq++;					/* odd: writer active */
	pg_write_barrier();

	CsnProto->current_version_slot = new_version_slot;

	pg_write_barrier();
	slot->installed = true;

	pg_write_barrier();
	CsnProto->publish_seq++;					/* even: writer done */
	CsnProto->published_commits++;

	LWLockRelease(&CsnProto->lock);

	/*
	 * Phase 4: AdvanceWatermark OUTSIDE PublishLock (Issue 15 fix in v9).
	 * In production this is lock-free with monotonic CAS; here we use a
	 * separate lock acquisition to demonstrate the structural separation.
	 */
maybe_advance:
	if (advance)
	{
		LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
		watermark = csn_proto_advance_watermark_locked();
		LWLockRelease(&CsnProto->lock);
	}
	else
	{
		watermark = CsnProto->published_csn;
	}

	PG_RETURN_INT64((int64) watermark);
}

PG_FUNCTION_INFO_V1(csn_mvcc_proto_advance_watermark);
Datum
csn_mvcc_proto_advance_watermark(PG_FUNCTION_ARGS)
{
	uint64		watermark;

	csn_proto_ensure_attached();
	LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
	watermark = csn_proto_advance_watermark_locked();
	LWLockRelease(&CsnProto->lock);

	PG_RETURN_INT64((int64) watermark);
}

/*
 * Abort a transaction (spec S4 v10: aborts do NOT enter the pending ring).
 *
 * Phase 2a: Set TxnStatusStore to ABORTED with per-slot generation and
 * build the new ActiveIndexVersion (REMOVE).  In production these run
 * outside PublishLock; here we use a brief lock acquisition.
 *
 * Phase 3: Minimal critical section --- seqlock odd, active-version swap,
 * seqlock even.  No ring slot to install, no AdvanceWatermark.
 */
PG_FUNCTION_INFO_V1(csn_mvcc_proto_abort);
Datum
csn_mvcc_proto_abort(PG_FUNCTION_ARGS)
{
	uint64		xid = (uint64) PG_GETARG_INT64(0);
	CsnProtoTxn *txn;
	int			new_version_slot;
	int			expected_base;

	csn_proto_ensure_attached();

	/*
	 * Phase 2a: TxnStatusStore_SetAborted + build version (outside the
	 * publish critical section in the spec).
	 */
	LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);

	txn = csn_proto_txn_locked(xid);
	if (txn->state != CSN_PROTO_TXN_INPROGRESS)
		elog(ERROR, "prototype xid " UINT64_FORMAT " is not in progress", xid);

	txn->slot_gen++;
	txn->state = CSN_PROTO_TXN_ABORTED;
	txn->commit_lsn = 0;
	pg_write_barrier();
	txn->slot_gen++;

	expected_base = CsnProto->current_version_slot;
	new_version_slot = csn_proto_build_version(xid, false);

	LWLockRelease(&CsnProto->lock);

	/*
	 * Phase 3: Minimal critical section.  Contains only seqlock parity
	 * flips and the active-version swap.  Release-rebuild-reacquire if
	 * the base version changed.
	 */
retry:
	LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);

	if (CsnProto->current_version_slot != expected_base)
	{
		CsnProto->versions[new_version_slot].used = false;
		LWLockRelease(&CsnProto->lock);

		LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
		expected_base = CsnProto->current_version_slot;
		new_version_slot = csn_proto_build_version(xid, false);
		LWLockRelease(&CsnProto->lock);
		goto retry;
	}

	CsnProto->publish_seq++;					/* odd */
	pg_write_barrier();

	CsnProto->current_version_slot = new_version_slot;

	pg_write_barrier();
	CsnProto->publish_seq++;					/* even */
	CsnProto->published_aborts++;

	LWLockRelease(&CsnProto->lock);

	PG_RETURN_VOID();
}

/*
 * Acquire a snapshot (spec S5: seqlock-gated O(1) acquisition).
 *
 * Reads GlobalPublishedCSN and current_active_version bracketed by
 * PublishSeq reads.  If PublishSeq is odd (writer active) or changes
 * between reads, we retry --- this is the seqlock protocol that ensures
 * no torn publication (C2) is observed.
 */
PG_FUNCTION_INFO_V1(csn_mvcc_proto_snapshot);
Datum
csn_mvcc_proto_snapshot(PG_FUNCTION_ARGS)
{
	uint64		snapid;
	uint64		snapshot_csn;
	int			version_slot;
	uint64		v1,
				v2;

	csn_proto_ensure_attached();

	do
	{
		v1 = CsnProto->publish_seq;
		if (v1 & 1)
			continue;

		snapshot_csn = CsnProto->published_csn;
		version_slot = CsnProto->current_version_slot;

		pg_read_barrier();
		v2 = CsnProto->publish_seq;
	} while (v1 != v2);

	LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
	snapid = csn_proto_snapshot_locked(snapshot_csn, version_slot);
	LWLockRelease(&CsnProto->lock);

	PG_RETURN_INT64((int64) snapid);
}

/*
 * C21 test helper: acquire a snapshot where CSN is read before a concurrent
 * ADD but the active_version is read after.  The newly-added xid leaks into
 * the snapshot's active set even though it was assigned after snapshot_csn
 * was read; visibility is conservative-safe (XS_INPROGRESS).
 */
PG_FUNCTION_INFO_V1(csn_mvcc_proto_snapshot_after_internal_add);
Datum
csn_mvcc_proto_snapshot_after_internal_add(PG_FUNCTION_ARGS)
{
	uint64		snapshot_csn;
	uint64		snapid;

	csn_proto_ensure_attached();
	LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
	snapshot_csn = CsnProto->published_csn;
	(void) csn_proto_assign_locked();
	snapid = csn_proto_snapshot_locked(snapshot_csn,
									   CsnProto->current_version_slot);
	LWLockRelease(&CsnProto->lock);

	PG_RETURN_INT64((int64) snapid);
}

PG_FUNCTION_INFO_V1(csn_mvcc_proto_last_assigned);
Datum
csn_mvcc_proto_last_assigned(PG_FUNCTION_ARGS)
{
	uint64		xid;

	csn_proto_ensure_attached();
	LWLockAcquire(&CsnProto->lock, LW_SHARED);
	xid = CsnProto->last_assigned_xid;
	LWLockRelease(&CsnProto->lock);

	PG_RETURN_INT64((int64) xid);
}

/*
 * Visibility check (spec S5 XactStatusForSnapshot).
 *
 * Uses per-slot generation counter to detect torn reads: generation is
 * odd while a writer is updating the slot, even when stable (spec S3:
 * "per-slot 64-bit generation counter is the unit of seqlock retry").
 */
PG_FUNCTION_INFO_V1(csn_mvcc_proto_visible);
Datum
csn_mvcc_proto_visible(PG_FUNCTION_ARGS)
{
	uint64		xid = (uint64) PG_GETARG_INT64(0);
	uint64		snapid = (uint64) PG_GETARG_INT64(1);
	CsnProtoSnapshot *snap;
	CsnProtoActiveVersion *av;
	CsnProtoTxnState state;
	uint64		commit_lsn;
	uint64		g1,
				g2;
	const char *result;

	csn_proto_ensure_attached();

	LWLockAcquire(&CsnProto->lock, LW_SHARED);
	if (snapid == 0 || snapid >= CSN_PROTO_MAX_SNAPSHOTS ||
		!CsnProto->snapshots[snapid].used)
		elog(ERROR, "invalid prototype snapshot " UINT64_FORMAT, snapid);
	snap = &CsnProto->snapshots[snapid];
	av = &CsnProto->versions[snap->version_slot];
	LWLockRelease(&CsnProto->lock);

	if (xid == 0 || xid >= CSN_PROTO_MAX_XACTS)
		elog(ERROR, "prototype xid " UINT64_FORMAT " out of range", xid);

	/* Per-slot generation retry loop. */
	do
	{
		g1 = CsnProto->txns[xid].slot_gen;
		if (g1 & 1)
			continue;

		state = CsnProto->txns[xid].state;
		commit_lsn = CsnProto->txns[xid].commit_lsn;

		pg_read_barrier();
		g2 = CsnProto->txns[xid].slot_gen;
	} while (g1 != g2);

	switch (state)
	{
		case CSN_PROTO_TXN_ABORTED:
			result = "XS_ABORTED";
			break;
		case CSN_PROTO_TXN_INPROGRESS:
			result = "XS_INPROGRESS";
			break;
		case CSN_PROTO_TXN_COMMITTED:
			if (csn_proto_version_contains(av, xid))
				result = "XS_INPROGRESS";
			else if (commit_lsn > snap->snapshot_csn)
				result = "XS_FUTURE";
			else
				result = "XS_VISIBLE";
			break;
		case CSN_PROTO_TXN_UNINITIALIZED:
		default:
			result = "XS_ABORTED";
			break;
	}

	PG_RETURN_TEXT_P(cstring_to_text(result));
}

PG_FUNCTION_INFO_V1(csn_mvcc_proto_state);
Datum
csn_mvcc_proto_state(PG_FUNCTION_ARGS)
{
	StringInfoData buf;
	CsnProtoActiveVersion *av;

	csn_proto_ensure_attached();
	initStringInfo(&buf);

	LWLockAcquire(&CsnProto->lock, LW_SHARED);
	av = &CsnProto->versions[CsnProto->current_version_slot];
	appendStringInfo(&buf,
					 "published_csn=" UINT64_FORMAT
					 " publish_seq=" UINT64_FORMAT
					 " current_version=" UINT64_FORMAT
					 " active_count=%d ring_slots=%d commits=" UINT64_FORMAT
					 " aborts=" UINT64_FORMAT,
					 CsnProto->published_csn,
					 CsnProto->publish_seq,
					 av->id,
					 av->nxids,
					 CsnProto->ring_next,
					 CsnProto->published_commits,
					 CsnProto->published_aborts);
	LWLockRelease(&CsnProto->lock);

	PG_RETURN_TEXT_P(cstring_to_text(buf.data));
}

/*
 * Microbenchmark: assign/commit cycles with windowed active set.
 * Follows the spec's phase structure: pre-build outside the publish
 * critical section, minimal critical section (seqlock + swap + install),
 * and AdvanceWatermark outside the lock.
 */
PG_FUNCTION_INFO_V1(csn_mvcc_proto_bench);
Datum
csn_mvcc_proto_bench(PG_FUNCTION_ARGS)
{
	int32		iterations = PG_GETARG_INT32(0);
	int32		active_window = PG_GETARG_INT32(1);
	uint64		queue[CSN_PROTO_MAX_ACTIVE];
	int			head = 0;
	int			tail = 0;
	int			qlen = 0;
	uint64		committed = 0;
	instr_time	start;
	instr_time	elapsed;
	double		usec;
	double		commits_per_sec;
	StringInfoData buf;

	if (iterations <= 0)
		elog(ERROR, "iterations must be positive");
	if (active_window <= 0 || active_window >= CSN_PROTO_MAX_ACTIVE)
		elog(ERROR, "active_window must be between 1 and %d",
			 CSN_PROTO_MAX_ACTIVE - 1);
	if (iterations * 2 + active_window + 10 >= CSN_PROTO_MAX_VERSIONS)
		elog(ERROR, "iterations too large for prototype version arena");

	csn_proto_ensure_attached();
	LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
	csn_proto_reset_locked();
	LWLockRelease(&CsnProto->lock);

	INSTR_TIME_SET_CURRENT(start);

	for (int i = 0; i < iterations; i++)
	{
		uint64		xid;

		LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
		xid = csn_proto_assign_locked();
		LWLockRelease(&CsnProto->lock);

		queue[tail] = xid;
		tail = (tail + 1) % CSN_PROTO_MAX_ACTIVE;
		qlen++;

		if (qlen >= active_window)
		{
			int			slotno;
			int			new_version_slot;
			uint64		commit_xid = queue[head];

			head = (head + 1) % CSN_PROTO_MAX_ACTIVE;
			qlen--;

			/* Phase 0-2a: reserve, fill, build version. */
			LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
			slotno = csn_proto_reserve_slot_locked();
			csn_proto_fill_slot_locked(slotno, commit_xid, committed + 1);
			new_version_slot = csn_proto_build_version(commit_xid, false);
			LWLockRelease(&CsnProto->lock);

			/* Phase 3: minimal critical section. */
			LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
			CsnProto->publish_seq++;
			pg_write_barrier();
			CsnProto->current_version_slot = new_version_slot;
			pg_write_barrier();
			CsnProto->ring[slotno].installed = true;
			pg_write_barrier();
			CsnProto->publish_seq++;
			CsnProto->published_commits++;
			LWLockRelease(&CsnProto->lock);

			/* Phase 4: AdvanceWatermark outside publish lock. */
			LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
			(void) csn_proto_advance_watermark_locked();
			LWLockRelease(&CsnProto->lock);

			committed++;
		}
	}

	while (qlen > 0)
	{
		int			slotno;
		int			new_version_slot;
		uint64		commit_xid = queue[head];

		head = (head + 1) % CSN_PROTO_MAX_ACTIVE;
		qlen--;

		LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
		slotno = csn_proto_reserve_slot_locked();
		csn_proto_fill_slot_locked(slotno, commit_xid, committed + 1);
		new_version_slot = csn_proto_build_version(commit_xid, false);
		LWLockRelease(&CsnProto->lock);

		LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
		CsnProto->publish_seq++;
		pg_write_barrier();
		CsnProto->current_version_slot = new_version_slot;
		pg_write_barrier();
		CsnProto->ring[slotno].installed = true;
		pg_write_barrier();
		CsnProto->publish_seq++;
		CsnProto->published_commits++;
		LWLockRelease(&CsnProto->lock);

		LWLockAcquire(&CsnProto->lock, LW_EXCLUSIVE);
		(void) csn_proto_advance_watermark_locked();
		LWLockRelease(&CsnProto->lock);

		committed++;
	}

	elapsed = start;
	INSTR_TIME_SET_CURRENT(start);
	INSTR_TIME_SUBTRACT(start, elapsed);
	usec = INSTR_TIME_GET_MICROSEC(start);
	commits_per_sec = committed * 1000000.0 / Max(usec, 1.0);

	initStringInfo(&buf);
	appendStringInfo(&buf,
					 "iterations=%d active_window=%d committed=" UINT64_FORMAT
					 " elapsed_us=%.0f commits_per_sec=%.2f",
					 iterations, active_window, committed, usec,
					 commits_per_sec);

	PG_RETURN_TEXT_P(cstring_to_text(buf.data));
}
