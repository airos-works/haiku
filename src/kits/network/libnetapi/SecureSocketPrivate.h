/*
 * Copyright 2014 Haiku, Inc.
 * Distributed under the terms of the MIT License.
 */


#ifndef _SECURE_SOCKET_PRIVATE_H
#define _SECURE_SOCKET_PRIVATE_H

#include <SecureSocket.h>

class BSecureSocket::Private {
public:
	virtual ~Private() {}
	static Private* Create(status_t& status);
	virtual Private* Clone(BSecureSocket* owner) const = 0;
	virtual status_t Setup(BSecureSocket* owner, int socket, const char* host) = 0;
	virtual status_t Handshake(bool accept) = 0;
	virtual void Shutdown(bool notifyPeer) = 0;
	virtual bool HasPendingData() const = 0;
	virtual ssize_t Read(void* buffer, size_t size) = 0;
	virtual ssize_t Write(const void* buffer, size_t size) = 0;
};

#endif
