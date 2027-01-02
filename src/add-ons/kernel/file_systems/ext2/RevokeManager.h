/*
 * Copyright 2001-2010, Haiku Inc. All rights reserved.
 * This file may be used under the terms of the MIT License.
 *
 * Authors:
 *		Janito V. Ferreira Filho
 */
#ifndef REVOKEMANAGER_H
#define REVOKEMANAGER_H

#include "Journal.h"


struct JournalRevokeHeader;

class RevokeManager {
public:
						RevokeManager();
	virtual				~RevokeManager() = 0;

	virtual	status_t	Insert(fsblock_t block, uint32 commitID) = 0;
	virtual	status_t	Remove(fsblock_t block) = 0;
	virtual	bool		Lookup(fsblock_t block, uint32 commitID) = 0;
			
			uint32		NumRevokes() { return fRevokeCount; }

			status_t	ScanRevokeBlock(JournalRevokeHeader* revokeBlock,
							uint32 commitID, size_t limit, bool has64bits);

protected:
			uint32		fRevokeCount;
		};

#endif	// REVOKEMANAGER_H

