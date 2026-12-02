/*
 * Copyright 2013-2016 Haiku, Inc.
 * Copyright 2011-2015, Axel Dörfler, axeld@pinc-software.de.
 * Copyright 2016, Rene Gollent, rene@gollent.com.
 * Copyright 2010, Clemens Zeidler <haiku@clemens-zeidler.de>
 * Distributed under the terms of the MIT License.
 */


#include <SecureSocket.h>

#include "CertificatePrivate.h"
#include "SecureSocketPrivate.h"
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509v3.h>

#include <fcntl.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include <Certificate.h>
#include <FindDirectory.h>
#include <Path.h>

#include <new>

//#define TRACE_SOCKET
#ifdef TRACE_SOCKET
#	define TRACE(x...) printf(x)
#else
#	define TRACE(x...) ;
#endif

//#define TRACE_SESSION_KEY


#ifdef TRACE_SESSION_KEY

// print client random id and master key in NSS keylog format
// as session ID is not enough.
int SSL_SESSION_print_client_random(BIO *bp, const SSL *ssl)
{
	const SSL_SESSION *x = SSL_get_session(ssl);
	size_t i;

	if (x == NULL)
		goto err;
	if (x->session_id_length == 0 || x->master_key_length == 0)
		goto err;

	if (BIO_puts(bp, "CLIENT_RANDOM ") <= 0)
		goto err;

	for (i = 0; i < sizeof(ssl->s3->client_random); i++) {
		if (BIO_printf(bp, "%02X", ssl->s3->client_random[i]) <= 0)
			goto err;
	}
	if (BIO_puts(bp, " ") <= 0)
		goto err;
	for (i = 0; i < (size_t)x->master_key_length; i++) {
		if (BIO_printf(bp, "%02X", x->master_key[i]) <= 0)
			goto err;
	}
	if (BIO_puts(bp, "\n") <= 0)
		goto err;

	return (1);
err:
	return (0);
}


#endif /* TRACE_SESSION_KEY */

namespace BPrivate {

class OpenSSLBackend {
public:
	class Certificate : public BCertificate::Private {
	public:
		Certificate(X509* data);
		virtual ~Certificate();
		virtual Certificate* Clone() const;
		virtual int Version() const;
		virtual time_t StartDate() const;
		virtual time_t ExpirationDate() const;
		virtual bool IsValidAuthority() const;
		virtual bool IsSelfSigned() const;
		virtual BString Issuer() const;
		virtual BString Subject() const;
		virtual BString SignatureAlgorithm() const;
		virtual BString String() const;
		virtual bool Equals(const BCertificate::Private& other) const;
		X509* fX509;
	};

	class Socket : public BSecureSocket::Private {
	public:
		Socket();
		virtual ~Socket();
		virtual Socket* Clone(BSecureSocket* owner) const;
		virtual status_t Setup(BSecureSocket* owner, int socket, const char* host);
		virtual status_t Handshake(bool accept);
		virtual void Shutdown(bool notifyPeer);
		virtual bool HasPendingData() const;
		virtual ssize_t Read(void* buffer, size_t size);
		virtual ssize_t Write(const void* buffer, size_t size);

	private:
		status_t ErrorCode(int returnValue);
		static SSL_CTX* Context();
		static int VerifyCallback(int ok, X509_STORE_CTX* ctx);
		static void _CreateContext();

		SSL* fSSL;
		BSecureSocket* fOwner;
		static int sDataIndex;
		static SSL_CTX* sContext;
		static pthread_once_t sInitOnce;
#ifdef TRACE_SESSION_KEY
		static BIO* sKeyLogBIO;
#endif
	};

	static void* Create()
	{
		return static_cast<BSecureSocket::Private*>(new(std::nothrow) Socket);
	}
};


/* static */ SSL_CTX* OpenSSLBackend::Socket::sContext = NULL;
/* static */ int OpenSSLBackend::Socket::sDataIndex;
/* static */ pthread_once_t OpenSSLBackend::Socket::sInitOnce
	= PTHREAD_ONCE_INIT;
#ifdef TRACE_SESSION_KEY
/* static */ BIO* OpenSSLBackend::Socket::sKeyLogBIO = NULL;
#endif


OpenSSLBackend::Socket::Socket()
	:
	fSSL(NULL),
	fOwner(NULL)
{
}


OpenSSLBackend::Socket::~Socket()
{
	SSL_free(fSSL);
}


OpenSSLBackend::Socket*
OpenSSLBackend::Socket::Clone(BSecureSocket* owner) const
{
	Socket* copy = new(std::nothrow) Socket;
	if (copy != NULL)
		copy->fOwner = owner;
	if (copy != NULL && fSSL != NULL) {
		if (SSL_up_ref(fSSL) != 1) {
			delete copy;
			return NULL;
		}
		copy->fSSL = fSSL;
	}
	return copy;
}


status_t
OpenSSLBackend::Socket::ErrorCode(int returnValue)
{
	int error = SSL_get_error(fSSL, returnValue);
	switch (error) {
		case SSL_ERROR_NONE:
			// Shouldn't happen...
			return B_NO_ERROR;
		case SSL_ERROR_ZERO_RETURN:
			// Socket is closed
			return B_IO_ERROR;
		case SSL_ERROR_SSL:
			// Probably no certificate
			return B_NOT_ALLOWED;

		case SSL_ERROR_SYSCALL:
		{
			unsigned long error2;
			// Check for extra errors in the error stack...
			for (;;) {
				error2 = ERR_get_error();
				if (error2 == 0)
					break;
				fprintf(stderr, "SSL ERR %s\n", ERR_error_string(error2, NULL));
			}

			if (returnValue == 0)
			{
				// unexpected EOF, the remote host closed the socket without
				// telling us why.
				return ECONNREFUSED;
			}

			if (returnValue == -1)
			{
				fprintf(stderr, "SSL rv -1 %s\n", ERR_error_string(error, NULL));
				return errno;
			}

			fprintf(stderr, "SSL rv other %s\n", ERR_error_string(error, NULL));
			return B_ERROR;
		}

		case SSL_ERROR_WANT_READ:
		case SSL_ERROR_WANT_WRITE:
		case SSL_ERROR_WANT_CONNECT:
		case SSL_ERROR_WANT_ACCEPT:
		case SSL_ERROR_WANT_X509_LOOKUP:
		default:
			// TODO: translate SSL error codes!
			fprintf(stderr, "SSL other %s\n", ERR_error_string(error, NULL));
			return B_ERROR;
	}
}


/* static */ SSL_CTX*
OpenSSLBackend::Socket::Context()
{
	// We use lazy initialisation here, because reading certificates from disk
	// and parsing them is a relatively long operation and uses some memory.
	// We don't want programs that don't use SSL to waste resources with that.
	pthread_once(&sInitOnce, _CreateContext);

	return sContext;
}


/*!	This is called each time a certificate verification occurs. It allows us to
	catch failures and report them.
*/
/* static */ int
OpenSSLBackend::Socket::VerifyCallback(int ok, X509_STORE_CTX* ctx)
{
	// OpenSSL already checked the certificate again the certificate store for
	// us, and tells the result of that in the ok parameter.

	// If the verification succeeded, no need for any further checks. Let's
	// proceed with the connection.
	if (ok)
		return ok;

	// The certificate verification failed. Signal this to the BSecureSocket.

	// First of all, get the affected BSecureSocket
	SSL* ssl = (SSL*)X509_STORE_CTX_get_ex_data(ctx,
		SSL_get_ex_data_X509_STORE_CTX_idx());
	BSecureSocket* socket = (BSecureSocket*)SSL_get_ex_data(ssl, sDataIndex);

	// Get the certificate that we could not validate (this may not be the one
	// we got from the server, but something higher up in the certificate
	// chain)
	X509* x509 = X509_STORE_CTX_get_current_cert(ctx);
	Certificate* certificate
		= new(std::nothrow) Certificate(x509);

	if (certificate == NULL || certificate->fX509 == NULL) {
		delete certificate;
		return 0;
	}

	int error = X509_STORE_CTX_get_error(ctx);
	const char* message = X509_verify_cert_error_string(error);

	// Let the BSecureSocket (or subclass) decide if we should continue anyway.
	BCertificate failedCertificate(certificate);
	return socket->CertificateVerificationFailed(failedCertificate, message);
}


#if TRACE_SSL
static void apps_ssl_info_callback(const SSL *s, int where, int ret)
{
	const char *str;
	int w;

	w=where& ~SSL_ST_MASK;

	if (w & SSL_ST_CONNECT)
		str="SSL_connect";
	else if (w & SSL_ST_ACCEPT)
		str="SSL_accept";
	else
		str="undefined";

	if (where & SSL_CB_LOOP) {
		fprintf(stderr, "%s:%s\n", str, SSL_state_string_long(s));
	} else if (where & SSL_CB_ALERT) {
		str = (where & SSL_CB_READ) ? "read" : "write";
		fprintf(stderr, "SSL3 alert %s:%s:%s\n",
				str,
				SSL_alert_type_string_long(ret),
				SSL_alert_desc_string_long(ret));
	} else if (where & SSL_CB_EXIT) {
		if (ret == 0)
			fprintf(stderr, "%s:failed in %s\n",
					str, SSL_state_string_long(s));
		else if (ret < 0) {
			fprintf(stderr, "%s:error in %s\n",
					str, SSL_state_string_long(s));
		}
	}
}


#endif


/* static */ void
OpenSSLBackend::Socket::_CreateContext()
{
	X509_VERIFY_PARAM* verifyParam = NULL;
#ifdef TRACE_SESSION_KEY
	FILE *keylog = NULL;
	const char *logpath = NULL;
#endif

	// Use TLS-only version negotiation and require at least TLS 1.2. TLS 1.0
	// and 1.1 are obsolete and must not be enabled merely because the runtime
	// OpenSSL defaults still allow them.
	sContext = SSL_CTX_new(TLS_client_method());
	if (sContext == NULL)
		return;

	if (SSL_CTX_set_min_proto_version(sContext, TLS1_2_VERSION) != 1)
		goto fail;

#if TRACE_SSL
	// For debugging purposes: get all SSL messages to the standard error.
	SSL_CTX_set_info_callback(sContext, apps_ssl_info_callback);
#endif

	// Disable legacy protocols. They have known vulnerabilities.
	SSL_CTX_set_options(sContext, SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3);

	// Disable SSL/TLS compression to prevent the CRIME attack.
	SSL_CTX_set_options(sContext, SSL_OP_NO_COMPRESSION);

	// Don't bother us with ERROR_WANT_READ.
	SSL_CTX_set_mode(sContext, SSL_MODE_AUTO_RETRY);

	// Setup cipher suites.
	// Only accept reasonably secure ones ("HIGH") and disable some known
	// broken stuff (https://wiki.openssl.org/index.php/SSL/TLS_Client)
	if (SSL_CTX_set_cipher_list(sContext, "HIGH:!aNULL:!PSK:!SRP:!MD5:!RC4") != 1)
		goto fail;

	// Setup certificate verification. A failure here is not fatal: the CA
	// bundle is loaded by name below when OpenSSL's default file is missing.
	SSL_CTX_set_default_verify_file(sContext);

	// HaikuPorts' OpenSSL names Haiku's CA bundle as its default file. One
	// built without that patch (air/OS CI's arm64 OpenSSL) looks for its own
	// cert.pem, which is not there, and would trust no certificate at all:
	// then the bundle is loaded by name.
	if (access(X509_get_default_cert_file(), R_OK) != 0) {
		BPath bundle;
		if (find_directory(B_SYSTEM_DATA_DIRECTORY, &bundle) == B_OK
			&& bundle.Append("ssl/CARootCertificates.pem") == B_OK) {
			SSL_CTX_load_verify_locations(sContext, bundle.Path(), NULL);
		}
		ERR_clear_error();
	}

	// Setup certificate callback
	// OpenSSL defaults to SSL_VERIFY_NONE, which will trust any certificate
	// regardless of the callback result. SSL_VERIFY_PEER respects the callback
	// result.
	SSL_CTX_set_verify(sContext, SSL_VERIFY_PEER, VerifyCallback);

	// OpenSSL 1.0.2 and later: use the alternate "trusted first" algorithm to
	// validate certificate chains. This makes the validation stop as soon as a
	// recognized certificate is found in the chain, instead of validating the
	// whole chain, then seeing if the root certificate is known.
#ifdef X509_V_FLAG_TRUSTED_FIRST
	verifyParam = SSL_CTX_get0_param(sContext);
	if (verifyParam == NULL
		|| X509_VERIFY_PARAM_set_flags(verifyParam, X509_V_FLAG_TRUSTED_FIRST) != 1) {
		goto fail;
	}
#endif

	// Get an unique index number for storing application data in SSL
	// structs. We will store a pointer to the BSecureSocket class there.
	sDataIndex = SSL_get_ex_new_index(0, NULL, NULL, NULL, NULL);
	if (sDataIndex < 0)
		goto fail;

#ifdef TRACE_SESSION_KEY
	logpath = getenv("SSLKEYLOGFILE");
	if (logpath)
		keylog = fopen(logpath, "w+");
	if (keylog) {
		fprintf(keylog, "# Key Log File generated by Haiku Network Kit\n");
		sKeyLogBIO = BIO_new_fp(keylog, BIO_NOCLOSE);
	}
#endif
	return;

fail:
	SSL_CTX_free(sContext);
	sContext = NULL;
}


ssize_t
OpenSSLBackend::Socket::Read(void* buffer, size_t size)
{
	if (fSSL == NULL)
		return B_ERROR;
	if (SSL_set_ex_data(fSSL, sDataIndex, fOwner) != 1)
		return B_ERROR;

	int bytesRead;
	int retry;
	do {
		bytesRead = SSL_read(fSSL, buffer, size);
		if (bytesRead > 0)
			return bytesRead;

		if (errno != EINTR) {
			// Don't retry in cases of "no data available" for non-blocking
			// sockets.
			int error = SSL_get_error(fSSL, bytesRead);
			if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE)
				return B_WOULD_BLOCK;
		}

		// See if the error was retryable. We may have been interrupted by
		// a signal, in which case we will retry. But it is also possible that
		// another error has occurred which is not retryable. openssl will
		// decide for us here.
		retry = BIO_should_retry(SSL_get_rbio(fSSL));
	} while (retry != 0);

	return ErrorCode(bytesRead);
}


ssize_t
OpenSSLBackend::Socket::Write(const void* buffer, size_t size)
{
	if (fSSL == NULL)
		return B_ERROR;
	if (SSL_set_ex_data(fSSL, sDataIndex, fOwner) != 1)
		return B_ERROR;

	int bytesWritten;
	int retry;
	do {
		bytesWritten = SSL_write(fSSL, buffer, size);
		if (bytesWritten >= 0)
			return bytesWritten;

		if (errno != EINTR) {
			// Don't retry in cases of "no buffer space available" for
			// non-blocking sockets.
			int error = SSL_get_error(fSSL, bytesWritten);
			if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE)
				return B_WOULD_BLOCK;
		}

		// See if the error was retryable. We may have been interrupted by
		// a signal, in which case we will retry. But it is also possible that
		// another error has occurred which is not retryable. openssl will
		// decide for us here.
		retry = BIO_should_retry(SSL_get_wbio(fSSL));
	} while (retry != 0);

	return ErrorCode(bytesWritten);
}


status_t
OpenSSLBackend::Socket::Setup(BSecureSocket* owner, int socket, const char* host)
{
	SSL_free(fSSL);
	fOwner = owner;
	SSL_CTX* context = Context();
	fSSL = context != NULL ? SSL_new(context) : NULL;
	if (fSSL == NULL)
		return B_NO_MEMORY;
	// A copied BSecureSocket shares the TLS stream. Keep its transport
	// alive until the last reference to the SSL session goes away.
	int fd = fcntl(socket, F_DUPFD_CLOEXEC, 0);
	if (fd < 0)
		return errno;
	BIO* bio = BIO_new_socket(fd, BIO_CLOSE);
	if (bio == NULL) {
		close(fd);
		return B_NO_MEMORY;
	}
	SSL_set_bio(fSSL, bio, bio);
	if (SSL_set_ex_data(fSSL, sDataIndex, owner) != 1)
		return B_ERROR;
	if (host != NULL && host[0] != '\0') {
		if (SSL_set_tlsext_host_name(fSSL, host) != 1
			|| X509_VERIFY_PARAM_set1_host(SSL_get0_param(fSSL), host, 0) != 1) {
			return B_ERROR;
		}
	}
	return B_OK;
}


status_t
OpenSSLBackend::Socket::Handshake(bool accept)
{
	int result = accept ? SSL_accept(fSSL) : SSL_connect(fSSL);
	if (result <= 0)
		return ErrorCode(result);
#ifdef TRACE_SESSION_KEY
	fprintf(stderr, "SSL SESSION INFO:\n");
	//SSL_SESSION_print_fp(stderr, SSL_get_session(fSSL));
	SSL_SESSION_print_keylog(sKeyLogBIO, SSL_get_session(fSSL));
	SSL_SESSION_print_client_random(sKeyLogBIO, fSSL);
	fprintf(stderr, "\n");
#endif

	return B_OK;
}


void
OpenSSLBackend::Socket::Shutdown(bool notifyPeer)
{
	if (notifyPeer && fSSL != NULL && SSL_set_ex_data(fSSL, sDataIndex, fOwner) == 1)
		SSL_shutdown(fSSL);
	SSL_free(fSSL);
	fSSL = NULL;
}


bool
OpenSSLBackend::Socket::HasPendingData() const
{
	return fSSL != NULL && SSL_pending(fSSL) > 0;
}


extern "C" time_t timegm(struct tm* tm);


static time_t
parse_ASN1(const ASN1_TIME* asn1)
{
	if (asn1 == NULL)
		return B_BAD_DATA;

	// Certificates use either ASN1_UTCTIME or ASN1_GENERALIZEDTIME depending
	// on the represented year. Let OpenSSL parse either format instead of
	// assuming a two-digit year, then interpret the result as UTC.
	struct tm time = {};
	if (ASN1_TIME_to_tm(asn1, &time) != 1)
		return B_BAD_DATA;

	return timegm(&time);
}


static BString
decode_X509_NAME(X509_NAME* name)
{
	if (name == NULL)
		return BString();

	char* buffer = X509_NAME_oneline(name, NULL, 0);
	if (buffer == NULL)
		return BString();

	BString result(buffer);
	OPENSSL_free(buffer);
	return result;
}


int
OpenSSLBackend::Certificate::Version() const
{
	return X509_get_version(fX509) + 1;
}


time_t
OpenSSLBackend::Certificate::StartDate() const
{
	return parse_ASN1(X509_getm_notBefore(fX509));
}


time_t
OpenSSLBackend::Certificate::ExpirationDate() const
{
	return parse_ASN1(X509_getm_notAfter(fX509));
}


bool
OpenSSLBackend::Certificate::IsValidAuthority() const
{
	return X509_check_ca(fX509) > 0;
}


bool
OpenSSLBackend::Certificate::IsSelfSigned() const
{
	return X509_check_issued(fX509, fX509) == X509_V_OK;
}


BString
OpenSSLBackend::Certificate::Issuer() const
{
	X509_NAME* name = X509_get_issuer_name(fX509);
	return decode_X509_NAME(name);
}


BString
OpenSSLBackend::Certificate::Subject() const
{
	X509_NAME* name = X509_get_subject_name(fX509);
	return decode_X509_NAME(name);
}


BString
OpenSSLBackend::Certificate::SignatureAlgorithm() const
{
	int algorithmIdentifier;
	if (!X509_get_signature_info(fX509, NULL, &algorithmIdentifier,
			NULL, NULL)) {
		return BString("invalid");
	}

	if (algorithmIdentifier == NID_undef)
		return BString("undefined");

	const char* buffer = OBJ_nid2ln(algorithmIdentifier);
	return BString(buffer);
}


BString
OpenSSLBackend::Certificate::String() const
{
	BIO *buffer = BIO_new(BIO_s_mem());
	if (buffer == NULL)
		return BString();

	if (X509_print_ex(buffer, fX509, XN_FLAG_COMPAT, X509_FLAG_COMPAT) != 1) {
		BIO_free(buffer);
		return BString();
	}

	char* pointer;
	long length = BIO_get_mem_data(buffer, &pointer);
	BString result(pointer, length);

	BIO_free(buffer);
	return result;
}


bool
OpenSSLBackend::Certificate::Equals(const BCertificate::Private& other) const
{
	return X509_cmp(fX509, static_cast<const Certificate&>(other).fX509) == 0;
}


OpenSSLBackend::Certificate::Certificate(X509* data)
	:
	fX509(X509_dup(data))
{
}


OpenSSLBackend::Certificate::~Certificate()
{
	X509_free(fX509);
}


OpenSSLBackend::Certificate*
OpenSSLBackend::Certificate::Clone() const
{
	Certificate* copy = new(std::nothrow) Certificate(fX509);
	if (copy != NULL && copy->fX509 == NULL) {
		delete copy;
		return NULL;
	}
	return copy;
}

} // namespace BPrivate


extern "C" void*
create_tls_session()
{
	return BPrivate::OpenSSLBackend::Create();
}
