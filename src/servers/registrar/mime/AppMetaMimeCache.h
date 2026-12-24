/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _APP_META_MIME_CACHE_H
#define _APP_META_MIME_CACHE_H


#include <map>

#include <Entry.h>
#include <Locker.h>
#include <String.h>


struct stat;


namespace BPrivate {
namespace Storage {
namespace Mime {


class Database;


/*!	Remembers which application files are known to be in the database already.

	Every application asks for its type to be created when it starts, and
	whoever launches it does so before. Nothing has to be done for that as long
	as neither the file nor the database has changed.
*/
class AppMetaMimeCache {
public:
								AppMetaMimeCache(Database* database);

			bool				Contains(const entry_ref& ref);

	/*!	To be called before the file is looked at. */
			bool				Prepare(const entry_ref& ref,
									struct stat& _stat, int32& _generation);
	/*!	To be called when the database has everything from the file. */
			void				Add(const entry_ref& ref,
									const struct stat& stat, int32 generation);

	/*!	To be called when something was removed from the database. */
			void				MakeEmpty();

private:
			struct Info {
				ino_t			node;
				off_t			size;
				timespec		modified;
				timespec		changed;
				BString			signature;
			};
			struct RefLess {
				bool operator()(const entry_ref& a, const entry_ref& b) const;
			};
			typedef std::map<entry_ref, Info, RefLess> InfoMap;

			BLocker				fLock;
			Database*			fDatabase;
			InfoMap				fInfos;
			int32				fGeneration;
};


}	// namespace Mime
}	// namespace Storage
}	// namespace BPrivate


#endif	// _APP_META_MIME_CACHE_H
