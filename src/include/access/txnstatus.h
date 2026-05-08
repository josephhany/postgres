#ifndef TXNSTATUS_H
#define TXNSTATUS_H

#include "access/transam.h"
#include "c.h"
#include "storage/shmem.h"

/*
 * Placeholder state values for CSN-MVCC prototype scaffolding.
 * Full TxnStatusStore layout and APIs will be added incrementally.
 */
typedef enum TxnStatusState
{
	TXN_UNINITIALIZED = 0,
	TXN_INPROGRESS,
	TXN_COMMITTED,
	TXN_ABORTED,
	TXN_RECLAIMED
} TxnStatusState;

typedef struct TxnStatusEntry
{
	uint64		version;
	uint64		commit_csn;
	TxnStatusState state;
} TxnStatusEntry;

extern PGDLLIMPORT const ShmemCallbacks TxnStatusShmemCallbacks;
extern void TxnStatusStore_SetInProgress(FullTransactionId fxid);
extern void TxnStatusStore_SetCommitted(FullTransactionId fxid, uint64 commit_csn);
extern void TxnStatusStore_SetAborted(FullTransactionId fxid);
extern bool TxnStatusStore_Read(FullTransactionId fxid, TxnStatusEntry *entry);
extern bool TxnStatusStore_ReadXid(TransactionId xid, TxnStatusEntry *entry);

#endif							/* TXNSTATUS_H */
