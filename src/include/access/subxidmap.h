#ifndef SUBXIDMAP_H
#define SUBXIDMAP_H

#include "access/transam.h"
#include "c.h"

/*
 * Placeholder descriptor type for the CSN-MVCC subxid mapping layer.
 * Concrete storage/index APIs are introduced in later phases.
 */
typedef struct SubxidDesc
{
	int			nsubxids;
	TransactionId *subxids;
} SubxidDesc;

#endif							/* SUBXIDMAP_H */
