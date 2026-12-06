/*
 * Copyright 2013-2016 Haiku, Inc.
 * Copyright 2011-2015, Axel Dörfler, axeld@pinc-software.de.
 * Copyright 2016, Rene Gollent, rene@gollent.com.
 * Copyright 2010, Clemens Zeidler <haiku@clemens-zeidler.de>
 * Distributed under the terms of the MIT License.
 */


#include <SecureSocket.h>

#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>

#include <AutoDeleter.h>

#include "SecureSocketPrivate.h"


#ifdef OPENSSL_ENABLED
typedef void* (*create_session)();
static create_session sCreateSession;
static pthread_once_t sLoadOnce = PTHREAD_ONCE_INIT;


static void
load_backend()
{
	void* handle = dlopen("libbnetapi-openssl.so", RTLD_NOW | RTLD_LOCAL);
	if (handle != NULL) {
		sCreateSession = (create_session)dlsym(handle, "create_tls_session");
		if (sCreateSession == NULL)
			dlclose(handle);
		// Sessions and certificates use the backend's vtables for their lifetimes.
	}
}
#endif


BSecureSocket::Private*
BSecureSocket::Private::Create(status_t& status)
{
#ifdef OPENSSL_ENABLED
	pthread_once(&sLoadOnce, load_backend);
	if (sCreateSession != NULL) {
		Private* session = (Private*)sCreateSession();
		status = session != NULL ? B_OK : B_NO_MEMORY;
		return session;
	}
#endif
	status = B_UNSUPPORTED;
	return NULL;
}


BSecureSocket::BSecureSocket()
	:
	fPrivate(Private::Create(fInitStatus))
{
}


BSecureSocket::BSecureSocket(const BNetworkAddress& peer, bigtime_t timeout)
	:
	fPrivate(Private::Create(fInitStatus))
{
	Connect(peer, timeout);
}


BSecureSocket::BSecureSocket(const BSecureSocket& other)
	:
	BSocket(other),
	fPrivate(other.fPrivate != NULL ? other.fPrivate->Clone(this) : NULL)
{
	if (other.fPrivate != NULL && fPrivate == NULL)
		fInitStatus = B_NO_MEMORY;
}


BSecureSocket::~BSecureSocket()
{
	delete fPrivate;
}


status_t
BSecureSocket::Accept(BAbstractSocket*& _socket)
{
	if (fPrivate == NULL)
		return InitCheck();

	int fd = -1;
	BNetworkAddress peer;
	status_t error = AcceptNext(fd, peer);
	if (error != B_OK)
		return error;
	BSecureSocket* socket = new(std::nothrow) BSecureSocket();
	ObjectDeleter<BSecureSocket> socketDeleter(socket);
	if (socket == NULL || socket->InitCheck() != B_OK) {
		close(fd);
		return B_NO_MEMORY;
	}

	socket->_SetTo(fd, fLocal, peer);
	error = socket->_SetupAccept();
	if (error != B_OK)
		return error;

	_socket = socket;
	socketDeleter.Detach();

	return B_OK;
}


status_t
BSecureSocket::Connect(const BNetworkAddress& peer, bigtime_t timeout)
{
	status_t status = InitCheck();
	if (status != B_OK)
		return status;

	status = BSocket::Connect(peer, timeout);
	if (status != B_OK)
		return status;

	return _SetupConnect(peer.HostName().String());
}


void
BSecureSocket::Disconnect()
{
	if (IsConnected()) {
		if (fPrivate != NULL)
			fPrivate->Shutdown(true);

		BSocket::Disconnect();
	}
}


status_t
BSecureSocket::WaitForReadable(bigtime_t timeout) const
{
	if (fInitStatus != B_OK)
		return fInitStatus;
	if (fPrivate == NULL)
		return B_NO_INIT;
	if (!IsConnected())
		return B_ERROR;

	if (fPrivate->HasPendingData())
		return B_OK;

	return BSocket::WaitForReadable(timeout);
}


status_t
BSecureSocket::InitCheck()
{
	return fPrivate != NULL ? B_OK : (fInitStatus < B_OK ? fInitStatus : B_NO_INIT);
}


bool
BSecureSocket::CertificateVerificationFailed(BCertificate&, const char*)
{
	return false;
}


ssize_t
BSecureSocket::Read(void* buffer, size_t size)
{
	if (fPrivate == NULL)
		return InitCheck();
	if (!IsConnected())
		return B_ERROR;
	return fPrivate->Read(buffer, size);
}


ssize_t
BSecureSocket::Write(const void* buffer, size_t size)
{
	if (fPrivate == NULL)
		return InitCheck();
	if (!IsConnected())
		return B_ERROR;
	return fPrivate->Write(buffer, size);
}


status_t
BSecureSocket::_SetupCommon(const char* host)
{
	if (fPrivate == NULL)
		return InitCheck();
	status_t status = fPrivate->Setup(this, fSocket, host);
	if (status != B_OK) {
		fPrivate->Shutdown(false);
		BSocket::Disconnect();
	}
	return status;
}


status_t
BSecureSocket::_SetupConnect(const char* host)
{
	status_t status = _SetupCommon(host);
	if (status == B_OK) {
		status = fPrivate->Handshake(false);
		if (status != B_OK) {
			fPrivate->Shutdown(false);
			BSocket::Disconnect();
		}
	}
	return status;
}


status_t
BSecureSocket::_SetupAccept()
{
	status_t status = _SetupCommon();
	if (status == B_OK) {
		status = fPrivate->Handshake(true);
		if (status != B_OK) {
			fPrivate->Shutdown(false);
			BSocket::Disconnect();
		}
	}
	return status;
}
