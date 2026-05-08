#ifndef ACTIVEIDX_H
#define ACTIVEIDX_H

#include "access/transam.h"
#include "c.h"
#include "storage/shmem.h"

extern PGDLLIMPORT const ShmemCallbacks ActiveIndexShmemCallbacks;

extern void ActiveIndexInsert(FullTransactionId fxid);
extern void ActiveIndexRemove(FullTransactionId fxid);
extern bool ActiveIndexContains(FullTransactionId fxid);
extern uint64 ActiveIndexCount(void);
extern uint32 ActiveIndexCopy(TransactionId *xids, uint32 max_xids,
							  TransactionId *xmin, TransactionId *xmax);

#endif							/* ACTIVEIDX_H */
