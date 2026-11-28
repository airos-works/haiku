/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef SPICE_AGENT_H
#define SPICE_AGENT_H


#include <map>

#include <Locker.h>
#include <Messenger.h>
#include <String.h>
#include <StringList.h>

#include "Clipboard.h"
#include "WebDAV.h"


class SpiceAgent {
public:
								SpiceAgent(const BMessenger& application);
								~SpiceAgent();

			status_t			Start(const char* agentPort,
									const char* webdavPort);

			// on the application's thread
			void				GuestClipboardChanged();
			void				PastePromisedFiles(const BMessage* request);

private:
	struct Transfer;

	static	status_t			_ReaderEntry(void* self);
			void				_Reader();
	static	status_t			_ConnectionEntry(void* self);
			void				_WatchConnection();

			void				_HandleMessage(uint32 type, const uint8* data,
									uint32 size);
			status_t			_Send(uint32 type, const void* data,
									size_t size);
			status_t			_Send(uint32 type, const void* header,
									size_t headerSize, const void* data,
									size_t size);
			void				_AnnounceCapabilities(bool request);
			bool				_HostHas(uint32 capability) const;

			// clipboard
			bool				_TakeSelection(const uint8*& data,
									uint32& size, uint8& selection);
			void				_HostGrabbed(const uint8* data, uint32 size);
			void				_RequestNext();
			void				_HostData(const uint8* data, uint32 size);
			void				_HostRequests(const uint8* data, uint32 size);
			void				_SendClipboard(uint32 type,
									const void* data, size_t size);

			// files dropped onto the client's window
			void				_TransferStart(const uint8* data,
									uint32 size);
			void				_TransferData(const uint8* data,
									uint32 size);
			void				_TransferStatus(const uint8* data,
									uint32 size);
			void				_SendTransferStatus(uint32 id,
									uint32 result);
			void				_EndTransfer(Transfer* transfer,
									bool success);
			void				_CancelTransfers();

	static	status_t			_PasteEntry(void* data);
			void				_Paste(BStringList paths, entry_ref directory);

			BMessenger			fApplication;
			int					fFD;
			thread_id			fReader;
			thread_id			fConnectionWatcher;
			BLocker				fWriteLock;
			uint32				fHostCaps;
			int32				fMaxClipboard;
			bool				fQuit;

			// what the host's clipboard has, while it is taken over
			BLocker				fLock;
			uint32				fGrabTypes[8];
			int32				fGrabCount;
			int32				fGrabNext;
			uint32				fRequested;
			HostClipboard*		fPending;
			bool				fGuestOwns;
				// the host was told the guest has the clipboard

			// the host's files on the clipboard
			int64				fFilesToken;
			BStringList			fFilePaths;
			WebDAVChannel		fWebDAV;

			std::map<uint32, Transfer*> fTransfers;
};


#endif	// SPICE_AGENT_H
