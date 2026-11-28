/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef VM_AGENT_WEBDAV_H
#define VM_AGENT_WEBDAV_H


#include <map>
#include <pthread.h>

#include <DataIO.h>
#include <Locker.h>
#include <ObjectList.h>
#include <String.h>


/*!	A WebDAV client over SPICE's WebDAV channel: the files a SPICE client
	(virt-viewer, virt-manager, remote-viewer) shares, among them the files
	copied on the host while the clipboard is shared, are served by a WebDAV
	server inside the client. Each HTTP connection is a numbered stream
	multiplexed onto the channel.
*/
class WebDAVChannel {
public:
	struct Entry {
		BString		path;		// decoded absolute path on the server
		BString		name;
		bool		isFolder;
		off_t		size;		// -1 if unknown
	};
	typedef BObjectList<Entry, true> EntryList;

	typedef bool (*ProgressFunction)(void* cookie, off_t bytes);
		// return false to cancel

								WebDAVChannel();
								~WebDAVChannel();

			status_t			Open(const char* devicePath);
			void				Close();
			bool				IsOpen() const { return fFD >= 0; }

			// Lists a folder (depth 1, without the folder itself), or
			// describes a file (only that entry, isFolder false).
			status_t			List(const char* path, Entry& self,
									EntryList& children);
			status_t			Get(const char* path, BDataIO& output,
									ProgressFunction progress, void* cookie);

	static	BString				EncodePath(const char* path);
	static	BString				DecodePath(const char* path);

private:
	struct Client;

			status_t			_Exchange(const BString& request,
									int32& statusCode, BDataIO& body,
									ProgressFunction progress, void* cookie);
			Client*				_NewClient();
			void				_RemoveClient(Client* client);
			status_t			_SendFrame(int64 id, const void* data,
									uint16 size);
			status_t			_Read(Client* client, void* buffer,
									size_t size, size_t* _read,
									bool exactly);
			status_t			_ReadLine(Client* client, BString& line);

	static	status_t			_ReaderEntry(void* self);
			void				_Reader();

			int					fFD;
			thread_id			fReader;
			BLocker				fWriteLock;
			pthread_mutex_t		fLock;
			std::map<int64, Client*> fClients;
			int64				fNextClient;
			bool				fFailed;
};


#endif	// VM_AGENT_WEBDAV_H
