/*
 * Copyright 2010-2021 Haiku Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Christophe Huriaux, c.huriaux@gmail.com
 *		Niels Sascha Reedijk, niels.reedijk@gmail.com
 *		Adrien Destugues, pulkomandy@pulkomandy.tk
 *		Stephan Aßmus, superstippi@gmx.de
 */


#include <HttpRequest.h>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <cstdlib>
#include <new>
#include <vector>

#include <AutoDeleter.h>
#include <Certificate.h>
#include <Debug.h>
#include <DynamicBuffer.h>
#include <File.h>
#include <ProxySecureSocket.h>
#include <Socket.h>
#include <SecureSocket.h>
#include <StackOrHeapArray.h>
#include <StringList.h>
#include <ZlibCompressionAlgorithm.h>

using namespace BPrivate::Network;


static const int32 kHttpBufferSize = 4096;
static const int32 kReceiveBufferSize = 32768;
static const bigtime_t kAddressAttemptTimeout = 1500000;
	// Allow one SYN retransmission before trying the next address.

// The most a response may send before the end of its header section: its
// status line and fields are kept in memory.
static const off_t kMaxResponseHeaderSize = 256 * 1024;


// The Referer sent for a request to another URL: without user name,
// password or fragment (RFC 9110 section 10.1.3).
static BString
referer_for(const BUrl& url)
{
	BUrl referer(url);
	referer.SetUserName("");
	referer.SetPassword("");
	BString string = referer.UrlString();
	if (referer.HasFragment())
		string.Truncate(string.Length() - referer.Fragment().Length() - 1);
	return string;
}


namespace BPrivate {

	// What the secure sockets of a request need to know about it. The socket may
	// be used by other requests later.
	class RequestCertificateChecker
	{
		public:
			RequestCertificateChecker(BHttpRequest* request)
				:
				fRequest(request),
				fHasException(false)
			{
			}

			virtual ~RequestCertificateChecker()
			{
			}

			void			ForgetRequest()
								{ fRequest = NULL; }

			// The certificate was not valid, but the user or the context of
			// this very request accepted it.
			bool			HasException() const
								{ return fHasException; }

		protected:
			bool			Check(BCertificate& certificate,
								const char* message);

		private:
			BHttpRequest*	fRequest;
			bool			fHasException;
	};


	class CheckedSecureSocket: public BSecureSocket,
		public RequestCertificateChecker
	{
		public:
			CheckedSecureSocket(BHttpRequest* request);

			status_t		StartTLS(const char* host)
								{ return _SetupConnect(host); }

			bool			CertificateVerificationFailed(BCertificate& certificate,
					const char* message);
	};


	CheckedSecureSocket::CheckedSecureSocket(BHttpRequest* request)
		:
		BSecureSocket(),
		RequestCertificateChecker(request)
	{
	}


	bool
	CheckedSecureSocket::CertificateVerificationFailed(BCertificate& certificate,
		const char* message)
	{
		return Check(certificate, message);
	}


	class CheckedProxySecureSocket: public BProxySecureSocket,
		public RequestCertificateChecker
	{
		public:
			CheckedProxySecureSocket(const BNetworkAddress& proxy, BHttpRequest* request);

			bool			CertificateVerificationFailed(BCertificate& certificate,
					const char* message);
	};


	CheckedProxySecureSocket::CheckedProxySecureSocket(const BNetworkAddress& proxy,
		BHttpRequest* request)
		:
		BProxySecureSocket(proxy),
		RequestCertificateChecker(request)
	{
	}


	bool
	CheckedProxySecureSocket::CertificateVerificationFailed(BCertificate& certificate,
		const char* message)
	{
		return Check(certificate, message);
	}


	bool
	RequestCertificateChecker::Check(BCertificate& certificate,
		const char* message)
	{
		if (fRequest == NULL
			|| !fRequest->_CertificateVerificationFailed(certificate, message)) {
			return false;
		}
		fHasException = true;
		return true;
	}
};


// #pragma mark - idle connections


namespace {

/*!	Connections that wait for another request to the same server. Opening one
	costs a round trip, or two and some milliseconds of computing with TLS, more
	than the answer for a small file does.

	There is no thread that closes them after a while: this code is linked
	statically into add-ons too, and those can be unloaded at any time. They
	are closed when the next request to any server notices that they are too
	old. Until then the server usually has closed its side.
*/
class IdleConnections {
public:
								IdleConnections();
								~IdleConnections();

			void				Add(BAbstractSocket* socket,
									const BString& key);
			BAbstractSocket*	Take(const BString& key);
			void				Forget(const BString& keyEnd);

	static	IdleConnections&	Default()
									{ return sDefault; }

private:
			struct Connection {
				BAbstractSocket* socket;
				BString			key;
				bigtime_t		idleSince;
				bigtime_t		realIdleSince;
				pid_t			team;

				Connection()
					:
					socket(NULL),
					idleSince(0),
					realIdleSince(0),
					team(-1)
				{
				}

				bool IsOurs() const
				{
					// After a fork() the connection still belongs to the
					// parent. (Deleting our copy of the socket is fine, that
					// does not send anything.)
					return team == getpid();
				}

				bool IsTooOld() const
				{
					// The system time does not advance while the computer
					// sleeps, and the real time can be changed.
					bigtime_t realIdle
						= real_time_clock_usecs() - realIdleSince;
					return system_time() - idleSince > kMaxIdleTime
						|| realIdle < 0 || realIdle > kMaxIdleTime;
				}
			};

			static const int32 kMaxConnections = 8;
			static const bigtime_t kMaxIdleTime = 30000000;
				// Many servers wait for 60 seconds or more, some only for 5.

			typedef std::vector<BAbstractSocket*> SocketList;

			void				_RemoveOld(SocketList& sockets);

			Connection			fConnections[kMaxConnections];
			bool				fIsGone;
									// The program exits, but there might
									// still be requests.

	static	IdleConnections		sDefault;
};


IdleConnections IdleConnections::sDefault;

static pthread_mutex_t sConnectionLock = PTHREAD_MUTEX_INITIALIZER;


IdleConnections::IdleConnections()
	:
	fIsGone(false)
{
}


IdleConnections::~IdleConnections()
{
	// Only close the file descriptors, for the case that this is an add-on that
	// is unloaded. When the program exits the SSL library may be gone already.
	pthread_mutex_lock(&sConnectionLock);
	for (int32 i = 0; i < kMaxConnections; i++) {
		if (fConnections[i].socket != NULL)
			close(fConnections[i].socket->Socket());
		fConnections[i].socket = NULL;
	}
	fIsGone = true;
	pthread_mutex_unlock(&sConnectionLock);
}


void
IdleConnections::Add(BAbstractSocket* socket, const BString& key)
{
	SocketList old;

	// Programs that are started in the meantime must not keep it open.
	fcntl(socket->Socket(), F_SETFD, FD_CLOEXEC);

	pthread_mutex_lock(&sConnectionLock);
	if (fIsGone) {
		pthread_mutex_unlock(&sConnectionLock);
		return;
	}
	_RemoveOld(old);

	// Use a free place, or that of the connection that is idle for longest.
	int32 place = 0;
	for (int32 i = 0; i < kMaxConnections; i++) {
		if (fConnections[i].socket == NULL) {
			place = i;
			break;
		}
		if (fConnections[i].idleSince < fConnections[place].idleSince)
			place = i;
	}
	Connection& connection = fConnections[place];
	if (connection.socket != NULL)
		old.push_back(connection.socket);
	connection.socket = socket;
	connection.key = key;
	connection.idleSince = system_time();
	connection.realIdleSince = real_time_clock_usecs();
	connection.team = getpid();
	pthread_mutex_unlock(&sConnectionLock);

	for (size_t i = 0; i < old.size(); i++)
		delete old[i];
}


/*!	Returns a connection the server has not closed so far, or \c NULL.
*/
BAbstractSocket*
IdleConnections::Take(const BString& key)
{
	SocketList old;
	BAbstractSocket* socket;
	do {
		pthread_mutex_lock(&sConnectionLock);
		_RemoveOld(old);

		// the most recently used one is the most likely to be open
		Connection* found = NULL;
		for (int32 i = 0; i < kMaxConnections; i++) {
			Connection& connection = fConnections[i];
			if (connection.socket != NULL && connection.key == key
				&& (found == NULL || connection.idleSince > found->idleSince)) {
				found = &connection;
			}
		}
		socket = NULL;
		if (found != NULL) {
			socket = found->socket;
			found->socket = NULL;
		}
		pthread_mutex_unlock(&sConnectionLock);

		if (socket == NULL)
			break;
		if (socket->WaitForReadable(0) == B_WOULD_BLOCK)
			break;

		// The server has closed it, or sent something nobody asked for.
		old.push_back(socket);
	} while (true);

	for (size_t i = 0; i < old.size(); i++)
		delete old[i];
	return socket;
}


/*!	Makes sure that connections with a key that ends in \a keyEnd are not used
	anymore. This might be called when the program exits, so they are not
	closed here.
*/
void
IdleConnections::Forget(const BString& keyEnd)
{
	pthread_mutex_lock(&sConnectionLock);
	for (int32 i = 0; !fIsGone && i < kMaxConnections; i++) {
		if (fConnections[i].key.EndsWith(keyEnd))
			fConnections[i].key = "";
	}
	pthread_mutex_unlock(&sConnectionLock);
}


void
IdleConnections::_RemoveOld(SocketList& sockets)
{
	for (int32 i = 0; i < kMaxConnections; i++) {
		if (fConnections[i].socket != NULL
			&& (fConnections[i].IsTooOld() || !fConnections[i].IsOurs())) {
			sockets.push_back(fConnections[i].socket);
			fConnections[i].socket = NULL;
		}
	}
}


}	// namespace


// #pragma mark - BHttpRequest


BHttpRequest::BHttpRequest(const BUrl& url, BDataIO* output, bool ssl,
	const char* protocolName, BUrlProtocolListener* listener,
	BUrlContext* context)
	:
	BNetworkRequest(url, output, listener, context, "BUrlProtocol.HTTP",
		protocolName),
	fSSL(ssl),
	fRequestMethod(B_HTTP_GET),
	fHttpVersion(B_HTTP_11),
	fResult(url),
	fRequestStatus(kRequestInitialState),
	fOptHeaders(NULL),
	fOptPostFields(NULL),
	fOptInputData(NULL),
	fOptInputDataSize(-1),
	fOptRangeStart(-1),
	fOptRangeEnd(-1),
	fOptFollowLocation(true),
	fKeepAlive(false)
{
	_ResetOptions();
	fSocket = NULL;
}


BHttpRequest::BHttpRequest(const BHttpRequest& other)
	:
	BNetworkRequest(other.Url(), other.Output(), other.fListener,
		other.fContext, "BUrlProtocol.HTTP", other.fSSL ? "HTTPS" : "HTTP"),
	fSSL(other.fSSL),
	fRequestMethod(other.fRequestMethod),
	fHttpVersion(other.fHttpVersion),
	fResult(other.fUrl),
	fRequestStatus(kRequestInitialState),
	fOptHeaders(NULL),
	fOptPostFields(NULL),
	fOptInputData(NULL),
	fOptInputDataSize(-1),
	fOptRangeStart(other.fOptRangeStart),
	fOptRangeEnd(other.fOptRangeEnd),
	fOptFollowLocation(other.fOptFollowLocation),
	fKeepAlive(false)
{
	_ResetOptions();
		// FIXME some options may be copied from other instead.
	fSocket = NULL;
}


BHttpRequest::~BHttpRequest()
{
	Stop();

	delete fSocket;

	delete fOptInputData;
	delete fOptHeaders;
	delete fOptPostFields;
}


void
BHttpRequest::SetMethod(const char* const method)
{
	fRequestMethod = method;
}


void
BHttpRequest::SetFollowLocation(bool follow)
{
	fOptFollowLocation = follow;
}


void
BHttpRequest::SetMaxRedirections(int8 redirections)
{
	fOptMaxRedirs = redirections;
}


void
BHttpRequest::SetReferrer(const BString& referrer)
{
	fOptReferer = referrer;
}


void
BHttpRequest::SetUserAgent(const BString& agent)
{
	fOptUserAgent = agent;
}


void
BHttpRequest::SetDiscardData(bool discard)
{
	fOptDiscardData = discard;
}


void
BHttpRequest::SetDisableListener(bool disable)
{
	fOptDisableListener = disable;
}


void
BHttpRequest::SetAutoReferrer(bool enable)
{
	fOptAutoReferer = enable;
}


void
BHttpRequest::SetStopOnError(bool stop)
{
	fOptStopOnError = stop;
}


void
BHttpRequest::SetUserName(const BString& name)
{
	fOptUsername = name;
}


void
BHttpRequest::SetPassword(const BString& password)
{
	fOptPassword = password;
}


void
BHttpRequest::SetRangeStart(off_t position)
{
	// This field is used within the transfer loop, so only
	// allow setting it before sending the request.
	if (fRequestStatus == kRequestInitialState)
		fOptRangeStart = position;
}


void
BHttpRequest::SetRangeEnd(off_t position)
{
	// This field could be used in the transfer loop, so only
	// allow setting it before sending the request.
	if (fRequestStatus == kRequestInitialState)
		fOptRangeEnd = position;
}


void
BHttpRequest::SetPostFields(const BHttpForm& fields)
{
	AdoptPostFields(new(std::nothrow) BHttpForm(fields));
}


void
BHttpRequest::SetHeaders(const BHttpHeaders& headers)
{
	AdoptHeaders(new(std::nothrow) BHttpHeaders(headers));
}


void
BHttpRequest::AdoptPostFields(BHttpForm* const fields)
{
	delete fOptPostFields;
	fOptPostFields = fields;

	if (fOptPostFields != NULL)
		fRequestMethod = B_HTTP_POST;
}


void
BHttpRequest::AdoptInputData(BDataIO* const data, const ssize_t size)
{
	delete fOptInputData;
	fOptInputData = data;
	fOptInputDataSize = size;
}


void
BHttpRequest::AdoptHeaders(BHttpHeaders* const headers)
{
	delete fOptHeaders;
	fOptHeaders = headers;
}


/*static*/ bool
BHttpRequest::IsInformationalStatusCode(int16 code)
{
	return (code >= B_HTTP_STATUS__INFORMATIONAL_BASE)
		&& (code <  B_HTTP_STATUS__INFORMATIONAL_END);
}


/*static*/ bool
BHttpRequest::IsSuccessStatusCode(int16 code)
{
	return (code >= B_HTTP_STATUS__SUCCESS_BASE)
		&& (code <  B_HTTP_STATUS__SUCCESS_END);
}


/*static*/ bool
BHttpRequest::IsRedirectionStatusCode(int16 code)
{
	return (code >= B_HTTP_STATUS__REDIRECTION_BASE)
		&& (code <  B_HTTP_STATUS__REDIRECTION_END);
}


/*static*/ bool
BHttpRequest::IsClientErrorStatusCode(int16 code)
{
	return (code >= B_HTTP_STATUS__CLIENT_ERROR_BASE)
		&& (code <  B_HTTP_STATUS__CLIENT_ERROR_END);
}


/*static*/ bool
BHttpRequest::IsServerErrorStatusCode(int16 code)
{
	return (code >= B_HTTP_STATUS__SERVER_ERROR_BASE)
		&& (code <  B_HTTP_STATUS__SERVER_ERROR_END);
}


/*static*/ int16
BHttpRequest::StatusCodeClass(int16 code)
{
	if (BHttpRequest::IsInformationalStatusCode(code))
		return B_HTTP_STATUS_CLASS_INFORMATIONAL;
	else if (BHttpRequest::IsSuccessStatusCode(code))
		return B_HTTP_STATUS_CLASS_SUCCESS;
	else if (BHttpRequest::IsRedirectionStatusCode(code))
		return B_HTTP_STATUS_CLASS_REDIRECTION;
	else if (BHttpRequest::IsClientErrorStatusCode(code))
		return B_HTTP_STATUS_CLASS_CLIENT_ERROR;
	else if (BHttpRequest::IsServerErrorStatusCode(code))
		return B_HTTP_STATUS_CLASS_SERVER_ERROR;

	return B_HTTP_STATUS_CLASS_INVALID;
}


const BUrlResult&
BHttpRequest::Result() const
{
	return fResult;
}


status_t
BHttpRequest::Stop()
{
	// Once fQuit is set the thread of the request leaves fSocket alone, see
	// _Connect() and _EndConnection().
	pthread_mutex_lock(&sConnectionLock);
	if (fRunning)
		fQuit = true;
	BAbstractSocket* socket = fSocket;
	pthread_mutex_unlock(&sConnectionLock);

	if (socket != NULL) {
		socket->Disconnect();
			// Unlock any pending connect, read or write operation.
	}
	return BNetworkRequest::Stop();
}


void
BHttpRequest::_ResetOptions()
{
	delete fOptPostFields;
	delete fOptHeaders;

	fOptFollowLocation = true;
	fOptMaxRedirs = 8;
	fOptReferer = "";
	fOptUserAgent = "Services Kit (Haiku)";
	fOptUsername = "";
	fOptPassword = "";
	fOptAuthMethods = B_HTTP_AUTHENTICATION_BASIC | B_HTTP_AUTHENTICATION_DIGEST
		| B_HTTP_AUTHENTICATION_IE_DIGEST;
	fOptHeaders = NULL;
	fOptPostFields = NULL;
	fOptSetCookies = true;
	fOptDiscardData = false;
	fOptStopOnError = false;
	fOptDisableListener = false;
	fOptAutoReferer = true;
}


// The host, path and query (and the scheme, through a proxy) go into the
// request line and the Host field as they are. Parsing a URL string refuses
// spaces, tabs, CR and LF, but the BUrl setters do not, so a URL built from
// untrusted parts could add lines of its own to the request. Other control
// characters are not allowed in a request line either (RFC 9112 section 3).
static bool
is_safe_in_request(const BString& string)
{
	for (int32 i = 0; i < string.Length(); i++) {
		unsigned char c = string.ByteAt(i);
		if (c <= 0x20 || c == 0x7f)
			return false;
	}
	return true;
}


status_t
BHttpRequest::_ProtocolLoop()
{
	// Writing to a connection that the server has closed must be an error, not
	// the end of the application. This thread only runs this request.
	sigset_t signals;
	sigemptyset(&signals);
	sigaddset(&signals, SIGPIPE);
	pthread_sigmask(SIG_BLOCK, &signals, NULL);

	// Initialize the request redirection loop
	int8 maxRedirs = fOptMaxRedirs;
	bool newRequest;
	bool credentialsSent = false;
		// Retry with credentials only once after a 401 (per URL)

	do {
		newRequest = false;

		// Result reset
		fHeaders.Clear();
		_ResultHeaders().Clear();

		if (!is_safe_in_request(fUrl.Host()) || !is_safe_in_request(fUrl.Path())
			|| !is_safe_in_request(fUrl.Request())
			|| !is_safe_in_request(fUrl.Protocol())) {
			_EmitDebug(B_URL_PROTOCOL_DEBUG_ERROR,
				"URL with a space or control character: not sent.");
			return B_BAD_VALUE;
		}

		BString host = fUrl.Host();
		int port = fSSL ? 443 : 80;

		if (fUrl.HasPort()) {
			port = fUrl.Port();
			// BNetworkAddress would cut a larger port to 16 bits; this also
			// covers a redirect to such a URL.
			if (port < 0 || port > 65535) {
				_EmitDebug(B_URL_PROTOCOL_DEBUG_ERROR,
					"Port out of range: %d.", port);
				return B_BAD_VALUE;
			}
		}

		if (fContext->UseProxy() && !fSSL) {
			host = fContext->GetProxyHost();
			port = fContext->GetProxyPort();
		}

		status_t result = fInputBuffer.InitCheck();
		if (result != B_OK)
			return result;

		if (!_ResolveHostName(host, port)) {
			_EmitDebug(B_URL_PROTOCOL_DEBUG_ERROR,
				"Unable to resolve hostname (%s), aborting.",
					fUrl.Host().String());
			return B_SERVER_NOT_FOUND;
		}

		status_t requestStatus = _MakeRequest();
		if (requestStatus != B_OK)
			return requestStatus;

		// Prepare the referer for the next request if needed
		if (fOptAutoReferer)
			fOptReferer = referer_for(fUrl);

		switch (StatusCodeClass(fResult.StatusCode())) {
			case B_HTTP_STATUS_CLASS_INFORMATIONAL:
				// Header 100:continue should have been
				// handled in the _MakeRequest read loop
				break;

			case B_HTTP_STATUS_CLASS_SUCCESS:
				break;

			case B_HTTP_STATUS_CLASS_REDIRECTION:
			{
				// Redirection has been explicitly disabled
				if (!fOptFollowLocation)
					break;

				int code = fResult.StatusCode();
				if (code == B_HTTP_STATUS_MOVED_PERMANENTLY
					|| code == B_HTTP_STATUS_FOUND
					|| code == B_HTTP_STATUS_SEE_OTHER
					|| code == B_HTTP_STATUS_TEMPORARY_REDIRECT) {
					BString locationUrl = fHeaders["Location"];

					fUrl = BUrl(fUrl, locationUrl);

					// 302 and 303 redirections also convert POST requests to GET
					// (and remove the posted form data)
					if ((code == B_HTTP_STATUS_FOUND
						|| code == B_HTTP_STATUS_SEE_OTHER)
						&& fRequestMethod == B_HTTP_POST) {
						SetMethod(B_HTTP_GET);
						delete fOptPostFields;
						fOptPostFields = NULL;
						delete fOptInputData;
						fOptInputData = NULL;
						fOptInputDataSize = 0;
					}

					if (--maxRedirs > 0) {
						newRequest = true;
						credentialsSent = false;

						// Redirections may need a switch from http to https.
						if (fUrl.Protocol() == "https")
							fSSL = true;
						else if (fUrl.Protocol() == "http")
							fSSL = false;

						// No Referer from https to http (RFC 9110
						// section 10.1.3)
						if (fOptAutoReferer && !fSSL
							&& fOptReferer.IStartsWith("https:")) {
							fOptReferer = "";
						}

						_EmitDebug(B_URL_PROTOCOL_DEBUG_TEXT,
							"Following: %s\n",
							fUrl.UrlString().String());
					}
				}
				break;
			}

			case B_HTTP_STATUS_CLASS_CLIENT_ERROR:
				if (fResult.StatusCode() == B_HTTP_STATUS_UNAUTHORIZED) {
					BHttpAuthentication* authentication
						= &fContext->GetAuthentication(fUrl);
					status_t status = B_OK;

					if (authentication->Method() == B_HTTP_AUTHENTICATION_NONE) {
						// There is no authentication context for this
						// url yet, so let's create one.
						BHttpAuthentication newAuth;
						newAuth.Initialize(fHeaders["WWW-Authenticate"]);
						fContext->AddAuthentication(fUrl, newAuth);

						// Get the copy of the authentication we just added.
						// That copy is owned by the BUrlContext and won't be
						// deleted (unlike the temporary object above)
						authentication = &fContext->GetAuthentication(fUrl);
					}

					newRequest = false;
					if (fOptUsername.Length() > 0 && status == B_OK
						&& !credentialsSent) {
						// If we received an username and password, add them
						// to the request. This will either change the
						// credentials for an existing request, or set them
						// for a new one we created just above.
						//
						// If this request handles HTTP redirections, it will
						// also automatically retry connecting and send the
						// login information.
						authentication->SetUserName(fOptUsername);
						authentication->SetPassword(fOptPassword);
						newRequest = true;
						credentialsSent = true;
					}
				}
				break;

			case B_HTTP_STATUS_CLASS_SERVER_ERROR:
				break;

			default:
			case B_HTTP_STATUS_CLASS_INVALID:
				break;
		}
	} while (newRequest);

	_EmitDebug(B_URL_PROTOCOL_DEBUG_TEXT,
		"%" B_PRId32 " headers and %" B_PRIuSIZE " bytes of data remaining",
		fHeaders.CountHeaders(), fInputBuffer.Size());

	if (fResult.StatusCode() == 404)
		return B_RESOURCE_NOT_FOUND;

	return B_OK;
}


// The codings of all the fields called name, in order, lower-cased. Each
// field is a comma-separated list, and coding names are case-insensitive
// (RFC 9110 sections 5.3 and 8.4.1, RFC 9112 section 7).
static void
get_codings(const BHttpHeaders& headers, const char* name,
	BStringList& codings)
{
	for (int32 i = 0; i < headers.CountHeaders(); i++) {
		const BHttpHeader& header = headers.HeaderAt(i);
		if (!header.NameIs(name))
			continue;

		BStringList list;
		BString(header.Value()).Split(",", true, list);
		for (int32 j = 0; j < list.CountStrings(); j++) {
			BString coding(list.StringAt(j));
			int32 parameters = coding.FindFirst(';');
			if (parameters >= 0)
				coding.Truncate(parameters);
			coding.Trim().ToLower();
			if (!coding.IsEmpty())
				codings.Add(coding);
		}
	}
}


// Whether the final response comes after this one.
static bool
is_interim_response(int32 statusCode)
{
	return statusCode >= 100 && statusCode < 200
		&& statusCode != B_HTTP_STATUS_SWITCHING_PROTOCOLS;
}


// Whether there is no doubt about the length of the response.
static bool
has_clear_length(const BHttpHeaders& headers)
{
	int32 count = 0;
	for (int32 i = 0; i < headers.CountHeaders(); i++) {
		const BHttpHeader& header = headers.HeaderAt(i);
		if (!header.NameIs("Content-Length"))
			continue;

		BString value(header.Value());
		value.Trim();
		if (++count > 1 || value.IsEmpty() || value.Length() > 18
			|| strspn(value, "0123456789") != (size_t)value.Length()) {
			return false;
		}
	}
	return count == 1;
}


// Whether the server or the proxy is going to close the connection.
static bool
closes_connection(const BHttpHeaders& headers, bool usesProxy)
{
	BStringList options;
	get_codings(headers, "Connection", options);
	if (usesProxy) {
		// never standardized, but sent by some
		get_codings(headers, "Proxy-Connection", options);
	}
	return options.HasString("close");
}


status_t
BHttpRequest::_Connect()
{
	pthread_mutex_lock(&sConnectionLock);
	BAbstractSocket* previousSocket = NULL;
	if (!fQuit) {
		// otherwise Stop() may be using it
		previousSocket = fSocket;
		fSocket = NULL;
	}
	pthread_mutex_unlock(&sConnectionLock);
	delete previousSocket;
	if (fQuit)
		return B_INTERRUPTED;

	if (fSSL && fContext->UseProxy()) {
		// The proxy resolves the origin. Never try a direct connection.
		BNetworkAddress proxy(fContext->GetProxyHost(), fContext->GetProxyPort());
		fSocket = new(std::nothrow) BPrivate::CheckedProxySecureSocket(proxy, this);
		if (fSocket == NULL)
			return B_NO_MEMORY;
		return fSocket->Connect(fRemoteAddr, fTimeout);
	}

	// _ResolveHostName picked the preferred address. Use the rest of the
	// same cached answer as alternatives. getaddrinfo can return a separate
	// entry for each socket type at the same address.
	const BString host = fRemoteAddr.HostName();
	BReference<const BNetworkAddressResolver> resolver
		= BNetworkAddressResolver::Resolve(host.String(), fRemoteAddr.Port());
	std::vector<BNetworkAddress> addresses;
	addresses.push_back(fRemoteAddr);
	uint32 cookie = 0;
	BNetworkAddress address;
	while (resolver.IsSet()
		&& resolver->GetNextAddress(&cookie, address) == B_OK) {
		if (std::find(addresses.begin(), addresses.end(), address) != addresses.end())
			continue;

		// Give IPv4 a turn before trying a second IPv6 address.
		if (address.Family() == AF_INET && addresses.size() > 1
			&& addresses[0].Family() == AF_INET6 && addresses[1].Family() != AF_INET)
			addresses.insert(addresses.begin() + 1, address);
		else
			addresses.push_back(address);
	}

	BPrivate::CheckedSecureSocket* secure = NULL;
	if (fSSL) {
		secure = new(std::nothrow) BPrivate::CheckedSecureSocket(this);
		fSocket = secure;
		if (secure != NULL && secure->InitCheck() != B_OK)
			return secure->InitCheck();
	} else
		fSocket = new(std::nothrow) BSocket();
	if (fSocket == NULL)
		return B_NO_MEMORY;

	// Share the connect timeout across attempts. A silent IPv6 path must
	// leave time for IPv4 even when the caller set a short timeout.
	BSocket* socket = static_cast<BSocket*>(fSocket);
	bigtime_t start = system_time();
	status_t status = B_ERROR;
	for (size_t i = 0; i < addresses.size(); i++) {
		if (fQuit)
			return B_INTERRUPTED;
		bigtime_t timeout = fTimeout > 0 ? fTimeout : B_INFINITE_TIMEOUT;
		if (timeout != B_INFINITE_TIMEOUT) {
			timeout -= system_time() - start;
			if (timeout <= 0)
				return B_TIMED_OUT;
		}
		if (i + 1 < addresses.size())
			timeout = max_c(1, min_c(timeout / 2, kAddressAttemptTimeout));

		_EmitDebug(B_URL_PROTOCOL_DEBUG_TEXT, "Connecting to %s",
			addresses[i].ToString().String());
		status = socket->BSocket::Connect(addresses[i], timeout);
		if (status == B_OK) {
			fRemoteAddr = addresses[i];
			status = socket->SetTimeout(fTimeout);
			// Only retry TCP. TLS verification always uses the original
			// name, and no request bytes have been sent to a failed peer.
			if (status == B_OK && secure != NULL)
				status = secure->StartTLS(host.String());
			return status;
		}

		// BSecureSocket::Disconnect only closes a connected socket.
		socket->BSocket::Disconnect();
		if (status == B_INTERRUPTED)
			break;
	}
	return status;
}


static BString
key_for_context(const BUrlContext* context)
{
	BString key;
	key.SetToFormat(" %p", context);
	return key;
}


/*!	To be called when the context is deleted: there might be another one at the
	same address soon.
*/
/*static*/ void
BHttpRequest::_ForgetConnections(const BUrlContext* context)
{
	IdleConnections::Default().Forget(key_for_context(context));
}


/*!	What a connection must have in common with this request to be used for it.
*/
BString
BHttpRequest::_ConnectionKey() const
{
	BString key;
	BString host = fUrl.Host();
	host.ToLower();
	const int port = fUrl.HasPort() ? fUrl.Port() : (fSSL ? 443 : 80);
	const bool useProxy = fContext->UseProxy();

	// Without TLS a proxy takes requests to all servers on one connection.
	if (fSSL || !useProxy)
		key << (fSSL ? "https://" : "http://") << host << ':' << port;
	if (useProxy) {
		key << " proxy " << fContext->GetProxyHost() << ':'
			<< fContext->GetProxyPort();
	}

	// Different contexts don't share anything, and should not become related
	// for the server either.
	return key << key_for_context(fContext);
}


/*!	Whether the request can be sent again without asking anyone. The server might
	close a connection at the very moment we send a request on it, and one
	cannot know if it was processed. So only a request that changes nothing may
	use a connection again.
*/
bool
BHttpRequest::_IsRepeatable() const
{
	return fOptPostFields == NULL && fOptInputData == NULL
		&& (fRequestMethod == B_HTTP_GET || fRequestMethod == B_HTTP_HEAD
			|| fRequestMethod == B_HTTP_OPTIONS);
}


/*!	Uses a connection that an earlier request has left open.
*/
bool
BHttpRequest::_ReuseConnection()
{
	BAbstractSocket* socket
		= IdleConnections::Default().Take(_ConnectionKey());
	if (socket == NULL)
		return false;
	if (socket->SetTimeout(fTimeout) != B_OK) {
		delete socket;
		return false;
	}

	pthread_mutex_lock(&sConnectionLock);
	BAbstractSocket* previousSocket = socket;
	const bool reuse = !fQuit;
	if (reuse) {
		previousSocket = fSocket;
		fSocket = socket;
	}
	pthread_mutex_unlock(&sConnectionLock);
	delete previousSocket;

	return reuse;
}


/*!	Done with the connection: keep it for the next request with the same \a key,
	or close it if that is \c NULL.
*/
void
BHttpRequest::_EndConnection(const BString* key)
{
	pthread_mutex_lock(&sConnectionLock);
	BAbstractSocket* socket = NULL;
	if (!fQuit) {
		// otherwise Stop() may be about to close it
		socket = fSocket;
		fSocket = NULL;
	}
	pthread_mutex_unlock(&sConnectionLock);
	if (socket == NULL)
		return;

	BPrivate::RequestCertificateChecker* checker
		= dynamic_cast<BPrivate::RequestCertificateChecker*>(socket);
	if (key == NULL || (checker != NULL && checker->HasException())) {
		socket->Disconnect();
		delete socket;
		return;
	}

	if (checker != NULL)
		checker->ForgetRequest();
	IdleConnections::Default().Add(socket, *key);
}


status_t
BHttpRequest::_MakeRequest()
{
	bool connectionDied = false;
	if (_IsRepeatable() && _ReuseConnection()) {
		status_t status = _MakeRequest(true, connectionDied);
		if (!connectionDied)
			return status;

		_EmitDebug(B_URL_PROTOCOL_DEBUG_TEXT,
			"The server has closed the connection, opening another.");
	}

	return _MakeRequest(false, connectionDied);
}


/*!	Sends the request and reads the response.
	\param reused Whether to use the present connection instead of a new one.
	\param _connectionDied Set to \c true if the connection was closed before
		anything of the response arrived. It is unknown then if the server got
		the request.
*/
status_t
BHttpRequest::_MakeRequest(bool reused, bool& _connectionDied)
{
	_connectionDied = false;

	const BString key = _ConnectionKey();

	status_t connectError = reused ? B_OK : _Connect();

	if (connectError != B_OK) {
		_EmitDebug(B_URL_PROTOCOL_DEBUG_ERROR, "Socket connection error %s",
			strerror(connectError));
		return connectError;
	}

	//! ProtocolHook:ConnectionOpened
	if (fListener != NULL)
		fListener->ConnectionOpened(this);

	_EmitDebug(B_URL_PROTOCOL_DEBUG_TEXT,
		reused ? "Using an open connection, sending request."
			: "Connection opened, sending request.");

	BString requestHeaders;
	requestHeaders.Append(_SerializeRequest());
	requestHeaders.Append(_SerializeHeaders());
	requestHeaders.Append("\r\n");
	bool requestSent = fSocket->WriteExactly(requestHeaders.String(),
		requestHeaders.Length()) == B_OK;
	_EmitDebug(B_URL_PROTOCOL_DEBUG_TEXT, "Request sent.");

	// (The server may have answered without waiting for all of it.)
	requestSent &= _SendPostData();
	fRequestStatus = kRequestInitialState;

	// Receive loop
	bool disableListener = false;
	bool receiveEnd = false;
	bool parseEnd = false;
	bool isComplete = false;
		// whether the response ended where it said it would
	bool hasBody = true;
	bool readByChunks = false;
	bool decompress = false;
	status_t readError = B_OK;
	ssize_t bytesRead = 0;
	off_t bytesReceived = 0;
	off_t bytesTotal = 0;
	size_t previousBufferSize = 0;
	off_t bytesUnpacked = 0;
	off_t headerBytesReceived = 0;
	ArrayDeleter<char> receiveBuffer(new(std::nothrow) char[kReceiveBufferSize]);
	char* inputTempBuffer = new(std::nothrow) char[kHttpBufferSize];
	ArrayDeleter<char> inputTempBufferDeleter(inputTempBuffer);
	if (!receiveBuffer.IsSet() || inputTempBuffer == NULL) {
		_EndConnection(NULL);
		return B_NO_MEMORY;
	}
	ssize_t inputTempSize = kHttpBufferSize;
	ssize_t chunkSize = -1;
	DynamicBuffer decompressorStorage;
	BDataIO* decompressingStream;
	ObjectDeleter<BDataIO> decompressingStreamDeleter;

	while (!fQuit && !(receiveEnd && parseEnd)) {
		if ((!receiveEnd) && (fInputBuffer.Size() == previousBufferSize)) {
			char* chunk = receiveBuffer.Get();
			bytesRead = fSocket->Read(chunk, kReceiveBufferSize);

			if (bytesRead <= 0 && bytesRead != B_WOULD_BLOCK && reused && !fQuit
				&& headerBytesReceived == 0) {
				_connectionDied = true;
				break;
			}

			if (bytesRead < 0) {
				// The socket blocks, so B_WOULD_BLOCK means that nothing
				// arrived within the timeout (SetTimeout()).
				readError = bytesRead == B_WOULD_BLOCK
					? B_TIMED_OUT : bytesRead;
				break;
			} else if (bytesRead == 0) {
				if (fRequestStatus < kRequestHeadersReceived) {
					// This is no response.
					readError = B_IO_ERROR;
					break;
				}
				// Check if we got the expected number of bytes.
				// Exceptions:
				// - If the content-length is not known (bytesTotal is 0), for
				//   example in the case of a chunked transfer, we can't know
				// - If the request method is "HEAD" which explicitly asks the
				//   server to not send any data (only the headers)
				if (bytesTotal > 0 && bytesReceived != bytesTotal) {
					readError = B_IO_ERROR;
					break;
				}
				// A chunked transfer must end with its last (0 size) chunk
				// (RFC 9112 section 7.1); without it the data is truncated.
				if (readByChunks
					&& fRequestStatus < kRequestContentReceived) {
					readError = B_IO_ERROR;
					break;
				}
				receiveEnd = true;
			}

			fInputBuffer.AppendData(chunk, bytesRead);
		} else
			bytesRead = 0;

		previousBufferSize = fInputBuffer.Size();

		if (fRequestStatus < kRequestHeadersReceived && bytesRead > 0)
			headerBytesReceived += bytesRead;

		if (fRequestStatus < kRequestStatusReceived) {
			_ParseStatus();

			if (fOptFollowLocation
					&& IsRedirectionStatusCode(fResult.StatusCode()))
				disableListener = true;

			if (fOptStopOnError
					&& fResult.StatusCode() >= B_HTTP_STATUS_CLASS_CLIENT_ERROR)
			{
				fQuit = true;
				break;
			}

			//! ProtocolHook:ResponseStarted
			if (fRequestStatus >= kRequestStatusReceived && fListener != NULL
					&& !disableListener
					&& !is_interim_response(fResult.StatusCode())) {
				fListener->ResponseStarted(this);
			}
		}

		if (fRequestStatus < kRequestHeadersReceived) {
			_ParseHeaders();

			// Checked once the data is parsed: the read that ends the header
			// section may also hold the start of the body.
			if (fRequestStatus < kRequestHeadersReceived
				&& headerBytesReceived > kMaxResponseHeaderSize) {
				_EmitDebug(B_URL_PROTOCOL_DEBUG_ERROR,
					"Response header section too large.");
				readError = B_BAD_DATA;
				break;
			}

			if (fRequestStatus >= kRequestHeadersReceived
				&& is_interim_response(fResult.StatusCode())) {
				// The response is still to come (RFC 9110 section 15.2).
				fHeaders.Clear();
				fRequestStatus = kRequestInitialState;
				continue;
			}

			if (fRequestStatus >= kRequestHeadersReceived) {
				_ResultHeaders() = fHeaders;

				// Parse received cookies
				if (fContext != NULL) {
					for (int32 i = 0;  i < fHeaders.CountHeaders(); i++) {
						if (fHeaders.HeaderAt(i).NameIs("Set-Cookie")) {
							fContext->GetCookieJar().AddCookie(
								fHeaders.HeaderAt(i).Value(), fUrl);
						}
					}
				}

				//! ProtocolHook:HeadersReceived
				if (fListener != NULL && !disableListener)
					fListener->HeadersReceived(this);


				// The body is chunked if chunked is the last transfer coding
				// (RFC 9112 section 6.3). Other codings are not asked for.
				BStringList transferCodings;
				get_codings(fHeaders, "Transfer-Encoding", transferCodings);
				int32 transferCount = transferCodings.CountStrings();
				if (transferCount > 0
					&& transferCodings.StringAt(transferCount - 1) == "chunked")
					readByChunks = true;

				// Only one content coding can be undone. x-gzip is gzip
				// (RFC 9110 section 8.4.1.3).
				BStringList contentCodings;
				get_codings(fHeaders, "Content-Encoding", contentCodings);
				BString contentEncoding;
				if (contentCodings.CountStrings() == 1)
					contentEncoding = contentCodings.StringAt(0);
				if (contentEncoding == "x-gzip")
					contentEncoding = "gzip";
				// We don't advertise "deflate" support (see above), but we
				// still try to decompress it, if a server ever sends a deflate
				// stream despite it not being in our Accept-Encoding list.
				if (contentEncoding == "gzip"
						|| contentEncoding == "deflate") {
					decompress = true;
					readError = BZlibCompressionAlgorithm()
						.CreateDecompressingOutputStream(&decompressorStorage,
							NULL, decompressingStream);
					if (readError != B_OK)
						break;

					decompressingStreamDeleter.SetTo(decompressingStream);
				}

				// With a Transfer-Encoding, Content-Length is to be ignored
				// (RFC 9112 section 6.3): the body ends with the last chunk,
				// or when the connection closes.
				int32 index = fHeaders.HasHeader("Content-Length");
				if (index != B_ERROR && transferCount == 0) {
					bytesTotal = atoll(fHeaders.HeaderAt(index).Value());
					if (!has_clear_length(fHeaders))
						fKeepAlive = false;
				} else
					bytesTotal = -1;

				if (closes_connection(fHeaders, fContext->UseProxy())
					|| (transferCount > 0 && !readByChunks)) {
					fKeepAlive = false;
				}

				if (fRequestMethod == B_HTTP_HEAD
					|| fResult.StatusCode() == 204
					|| fResult.StatusCode() == 304) {
					// A response to a HEAD request, a 204 ("no content") and a
					// 304 ("not modified") have no body, whatever their headers
					// say (RFC 9112 section 6.3).
					receiveEnd = true;
					readByChunks = false;
					hasBody = false;
					isComplete = fInputBuffer.Size() == 0;
				}
			}
		}

		if (fRequestStatus >= kRequestHeadersReceived) {
			// If Transfer-Encoding is chunked, we should read a complete
			// chunk in buffer before handling it
			if (readByChunks && fRequestStatus >= kRequestContentReceived) {
				// After the last chunk there can be more header fields, which
				// nobody is interested in. An empty line is the end.
				bytesRead = -1;
				BString line;
				while (bytesRead < 0 && _GetLine(line) == B_OK) {
					if (line.IsEmpty()) {
						// (Nothing may follow, and this is only reached again
						// when something did.)
						isComplete = !receiveEnd && fInputBuffer.Size() == 0;
						bytesRead = 0;
					}
				}
				if (bytesRead < 0 && receiveEnd) {
					// We have got the data, don't be strict.
					fInputBuffer = BNetBuffer();
					bytesRead = 0;
				}
				if (bytesRead < 0
					&& (off_t)fInputBuffer.Size() > kMaxResponseHeaderSize) {
					readError = B_BAD_DATA;
					break;
				}

				if (bytesRead == 0)
					receiveEnd = true;
			} else if (readByChunks) {
				if (chunkSize >= 0) {
					if ((ssize_t)fInputBuffer.Size() >= chunkSize + 2) {
							// 2 more bytes to handle the closing CR+LF
						bytesRead = chunkSize;
						if (inputTempSize < chunkSize + 2) {
							inputTempSize = chunkSize + 2;
							inputTempBuffer
								= new(std::nothrow) char[inputTempSize];
							inputTempBufferDeleter.SetTo(inputTempBuffer);
						}

						if (inputTempBuffer == NULL) {
							readError = B_NO_MEMORY;
							break;
						}

						fInputBuffer.RemoveData(inputTempBuffer,
							chunkSize + 2);
						chunkSize = -1;
					} else {
						// Not enough data, try again later
						bytesRead = -1;
					}
				} else {
					BString chunkHeader;
					if (_GetLine(chunkHeader) == B_ERROR) {
						chunkSize = -1;
						bytesRead = -1;
					} else {
						// Format of a chunk header:
						// <chunk size in hex>[; optional data]
						int32 semiColonIndex = chunkHeader.FindFirst(';', 0);

						// Cut-off optional data if present
						if (semiColonIndex != -1) {
							chunkHeader.Remove(semiColonIndex,
								chunkHeader.Length() - semiColonIndex);
						}

						// The size must be a hex number that leaves room
						// for the closing CR+LF.
						char* end = NULL;
						errno = 0;
						long size = strtol(chunkHeader.String(), &end, 16);
						if (errno != 0 || end == chunkHeader.String()
							|| size < 0 || size > (long)(SSIZE_MAX - 2)) {
							readError = B_BAD_DATA;
							break;
						}

						// A chunk of 0 bytes indicates the end of the chunked
						// transfer
						if (size > 0)
							chunkSize = size;
						else
							fRequestStatus = kRequestContentReceived;

						bytesRead = -1;
					}
				}
			} else {
				bytesRead = fInputBuffer.Size();

				if (bytesRead > 0) {
					if (inputTempSize < bytesRead) {
						inputTempSize = bytesRead;
						inputTempBuffer = new(std::nothrow) char[bytesRead];
						inputTempBufferDeleter.SetTo(inputTempBuffer);
					}

					if (inputTempBuffer == NULL) {
						readError = B_NO_MEMORY;
						break;
					}
					fInputBuffer.RemoveData(inputTempBuffer, bytesRead);
				}
			}

			if (bytesRead >= 0) {
				bytesReceived += bytesRead;

				if (fOutput != NULL && !disableListener) {
					if (decompress) {
						readError = decompressingStream->WriteExactly(
							inputTempBuffer, bytesRead);
						if (readError != B_OK)
							break;

						ssize_t size = decompressorStorage.Size();
						BStackOrHeapArray<char, 4096> buffer(size);
						size = decompressorStorage.Read(buffer, size);
						if (size > 0) {
							size_t written = 0;
							readError = fOutput->WriteExactly(buffer,
								size, &written);
							if (fListener != NULL && written > 0)
								fListener->BytesWritten(this, written);
							if (readError != B_OK)
								break;
							bytesUnpacked += size;
						}
					} else if (bytesRead > 0) {
						size_t written = 0;
						readError = fOutput->WriteExactly(inputTempBuffer,
							bytesRead, &written);
						if (fListener != NULL && written > 0)
							fListener->BytesWritten(this, written);
						if (readError != B_OK)
							break;
					}
				}

				if (fListener != NULL && !disableListener)
					fListener->DownloadProgress(this, bytesReceived,
						std::max((off_t)0, bytesTotal));

				if (hasBody && bytesTotal >= 0 && bytesReceived >= bytesTotal) {
					receiveEnd = true;
					isComplete = bytesReceived == bytesTotal;
				}

				if (decompress && receiveEnd && !disableListener) {
					readError = decompressingStream->Flush();

					if (readError == B_BUFFER_OVERFLOW)
						readError = B_OK;

					if (readError != B_OK)
						break;

					ssize_t size = decompressorStorage.Size();
					BStackOrHeapArray<char, 4096> buffer(size);
					size = decompressorStorage.Read(buffer, size);
					if (fOutput != NULL && size > 0 && !disableListener) {
						size_t written = 0;
						readError = fOutput->WriteExactly(buffer, size,
							&written);
						if (fListener != NULL && written > 0)
							fListener->BytesWritten(this, written);
						if (readError != B_OK)
							break;
						bytesUnpacked += size;
					}
				}
			}
		}

		parseEnd = (fInputBuffer.Size() == 0);
	}

	const bool keep = isComplete && fKeepAlive && requestSent
		&& !_connectionDied && readError == B_OK
		&& key == _ConnectionKey();
			// the proxy of the context might have been changed in the meantime
	_EndConnection(keep ? &key : NULL);

	if (readError != B_OK)
		return readError;

	return fQuit ? B_INTERRUPTED : B_OK;
}


void
BHttpRequest::_ParseStatus()
{
	// Status line should be formatted like: HTTP/M.m SSS ...
	// With:   M = Major version of the protocol
	//         m = Minor version of the protocol
	//       SSS = three-digit status code of the response
	//       ... = additional text info
	BString statusLine;
	if (_GetLine(statusLine) == B_ERROR)
		return;

	if (statusLine.CountChars() < 12)
		return;

	fRequestStatus = kRequestStatusReceived;

	// Before HTTP/1.1 connections were not kept open, unless both sides said
	// so, and that did not work with proxies.
	if (!statusLine.StartsWith("HTTP/1.") || statusLine.ByteAt(7) == '0')
		fKeepAlive = false;

	BString statusCodeStr;
	BString statusText;
	statusLine.CopyInto(statusCodeStr, 9, 3);
	_SetResultStatusCode(atoi(statusCodeStr.String()));

	// The reason phrase is optional (RFC 9112 section 4): "HTTP/1.1 200"
	// has none.
	if (statusLine.Length() > 13)
		statusLine.CopyInto(_ResultStatusText(), 13, statusLine.Length() - 13);
	else
		_ResultStatusText().Truncate(0);

	_EmitDebug(B_URL_PROTOCOL_DEBUG_TEXT, "Status line received: Code %d (%s)",
		atoi(statusCodeStr.String()), _ResultStatusText().String());
}


void
BHttpRequest::_ParseHeaders()
{
	BString currentHeader;
	while (_GetLine(currentHeader) != B_ERROR) {
		// An empty line means the end of the header section
		if (currentHeader.Length() == 0) {
			fRequestStatus = kRequestHeadersReceived;
			return;
		}

		_EmitDebug(B_URL_PROTOCOL_DEBUG_HEADER_IN, "%s",
			currentHeader.String());
		fHeaders.AddHeader(currentHeader.String());
	}
}


BString
BHttpRequest::_SerializeRequest()
{
	BString request(fRequestMethod);
	request << ' ';

	if (fContext->UseProxy()) {
		// When there is a proxy, the request must include the host and port so
		// the proxy knows where to send the request.
		request << Url().Protocol() << "://" << Url().Host();
		if (Url().HasPort())
			request << ':' << Url().Port();
	}

	if (Url().HasPath() && Url().Path().Length() > 0)
		request << Url().Path();
	else
		request << '/';

	if (Url().HasRequest())
		request << '?' << Url().Request();

	switch (fHttpVersion) {
		case B_HTTP_11:
			request << " HTTP/1.1\r\n";
			break;

		default:
		case B_HTTP_10:
			request << " HTTP/1.0\r\n";
			break;
	}

	_EmitDebug(B_URL_PROTOCOL_DEBUG_HEADER_OUT, "%s", request.String());

	return request;
}


BString
BHttpRequest::_SerializeHeaders()
{
	BHttpHeaders outputHeaders;

	// HTTP 1.1 additional headers
	if (fHttpVersion == B_HTTP_11) {
		BString host = Url().Host();
		if (Url().HasPort() && !_IsDefaultPort())
			host << ':' << Url().Port();

		outputHeaders.AddHeader("Host", host);

		outputHeaders.AddHeader("Accept", "*/*");
		outputHeaders.AddHeader("Accept-Encoding", "gzip");
			// Allows the server to compress data using the "gzip" format.
			// "deflate" is not supported, because there are two interpretations
			// of what it means (the RFC and Microsoft products), and we don't
			// want to handle this. Very few websites support only deflate,
			// and most of them will send gzip, or at worst, uncompressed data.

		// The connection is kept open, unless somebody says otherwise. If the
		// caller is in charge of the fields that tell how long the request is,
		// we don't rely on them.
		fKeepAlive = fOptHeaders == NULL
			|| (fOptHeaders->HasHeader("Connection") < 0
				&& fOptHeaders->HasHeader("Content-Length") < 0
				&& fOptHeaders->HasHeader("Transfer-Encoding") < 0
				&& fOptHeaders->HasHeader("Expect") < 0
				&& fOptHeaders->HasHeader("Upgrade") < 0);
		if (!fKeepAlive)
			outputHeaders.AddHeader("Connection", "close");
	} else
		fKeepAlive = false;

	// Classic HTTP headers
	if (fOptUserAgent.CountChars() > 0)
		outputHeaders.AddHeader("User-Agent", fOptUserAgent.String());

	if (fOptReferer.CountChars() > 0)
		outputHeaders.AddHeader("Referer", fOptReferer.String());

	// Optional range requests headers
	if (fOptRangeStart != -1 || fOptRangeEnd != -1) {
		if (fOptRangeStart == -1)
			fOptRangeStart = 0;
		BString range;
		if (fOptRangeEnd != -1) {
			range.SetToFormat("bytes=%" B_PRIdOFF "-%" B_PRIdOFF,
				fOptRangeStart, fOptRangeEnd);
		} else {
			range.SetToFormat("bytes=%" B_PRIdOFF "-", fOptRangeStart);
		}
		outputHeaders.AddHeader("Range", range.String());
	}

	// Authentication
	if (fContext != NULL) {
		BHttpAuthentication& authentication = fContext->GetAuthentication(fUrl);
		if (authentication.Method() != B_HTTP_AUTHENTICATION_NONE) {
			if (fOptUsername.Length() > 0) {
				authentication.SetUserName(fOptUsername);
				authentication.SetPassword(fOptPassword);
			}

			BString request(fRequestMethod);
			BString authorization
				= authentication.Authorization(fUrl, request);
			if (!authorization.IsEmpty())
				outputHeaders.AddHeader("Authorization", authorization);
		}
	}

	// Required headers for POST data
	if (fOptPostFields != NULL && fRequestMethod == B_HTTP_POST) {
		BString contentType;

		switch (fOptPostFields->GetFormType()) {
			case B_HTTP_FORM_MULTIPART:
				contentType << "multipart/form-data; boundary="
					<< fOptPostFields->GetMultipartBoundary() << "";
				break;

			case B_HTTP_FORM_URL_ENCODED:
				contentType << "application/x-www-form-urlencoded";
				break;
		}

		outputHeaders.AddHeader("Content-Type", contentType);
		outputHeaders.AddHeader("Content-Length",
			fOptPostFields->ContentLength());
	} else if (fOptInputData != NULL
			&& (fRequestMethod == B_HTTP_POST
			|| fRequestMethod == B_HTTP_PUT)) {
		if (fOptInputDataSize >= 0)
			outputHeaders.AddHeader("Content-Length", fOptInputDataSize);
		else
			outputHeaders.AddHeader("Transfer-Encoding", "chunked");
	}

	// Optional headers specified by the user
	if (fOptHeaders != NULL) {
		for (int32 headerIndex = 0; headerIndex < fOptHeaders->CountHeaders();
				headerIndex++) {
			BHttpHeader& optHeader = (*fOptHeaders)[headerIndex];
			int32 replaceIndex = outputHeaders.HasHeader(optHeader.Name());

			// Add or replace the current option header to the
			// output header list
			if (replaceIndex == -1)
				outputHeaders.AddHeader(optHeader.Name(), optHeader.Value());
			else
				outputHeaders[replaceIndex].SetValue(optHeader.Value());
		}
	}

	// Context cookies
	if (fOptSetCookies && fContext != NULL) {
		BString cookieString;

		BNetworkCookieJar::UrlIterator iterator
			= fContext->GetCookieJar().GetUrlIterator(fUrl);
		const BNetworkCookie* cookie = iterator.Next();
		if (cookie != NULL) {
			while (true) {
				cookieString << cookie->RawCookie(false);
				cookie = iterator.Next();
				if (cookie == NULL)
					break;
				cookieString << "; ";
			}

			outputHeaders.AddHeader("Cookie", cookieString);
		}
	}

	// Write output headers to output stream
	BString headerData;

	for (int32 headerIndex = 0; headerIndex < outputHeaders.CountHeaders();
			headerIndex++) {
		const char* header = outputHeaders.HeaderAt(headerIndex).Header();

		headerData << header;
		headerData << "\r\n";

		_EmitDebug(B_URL_PROTOCOL_DEBUG_HEADER_OUT, "%s", header);
	}

	return headerData;
}


// Writes the body of a request, and counts how much that is.
struct RequestBodyWriter {
	BAbstractSocket*	socket;
	off_t				written;
	bool				failed;

	RequestBodyWriter(BAbstractSocket* _socket)
		:
		socket(_socket),
		written(0),
		failed(false)
	{
	}

	void Write(const void* buffer, size_t size)
	{
		size_t bytesWritten = 0;
		if (socket->WriteExactly(buffer, size, &bytesWritten) != B_OK)
			failed = true;
		written += bytesWritten;
	}
};


/*!	Returns whether as much was sent as the header announced. Otherwise the
	server would take the next request for a part of this one, or the other way
	round.
*/
bool
BHttpRequest::_SendPostData()
{
	RequestBodyWriter body(fSocket);
	off_t announced = 0;

	if (fRequestMethod == B_HTTP_POST && fOptPostFields != NULL) {
		announced = fOptPostFields->ContentLength();
		if (fOptPostFields->GetFormType() != B_HTTP_FORM_MULTIPART) {
			BString outputBuffer = fOptPostFields->RawData();
			_EmitDebug(B_URL_PROTOCOL_DEBUG_TRANSFER_OUT,
				"%s", outputBuffer.String());
			body.Write(outputBuffer.String(), outputBuffer.Length());
		} else {
			for (BHttpForm::Iterator it = fOptPostFields->GetIterator();
				const BHttpFormData* currentField = it.Next();
				) {
				_EmitDebug(B_URL_PROTOCOL_DEBUG_TRANSFER_OUT,
					it.MultipartHeader().String());
				body.Write(it.MultipartHeader().String(),
					it.MultipartHeader().Length());

				switch (currentField->Type()) {
					default:
					case B_HTTPFORM_UNKNOWN:
						ASSERT(0);
						break;

					case B_HTTPFORM_STRING:
						body.Write(currentField->String().String(),
							currentField->String().Length());
						break;

					case B_HTTPFORM_FILE:
						{
							BFile upFile(currentField->File().Path(),
								B_READ_ONLY);
							char readBuffer[kHttpBufferSize];
							ssize_t readSize;
							off_t totalSize = 0;
							off_t sent = 0;

							if (upFile.GetSize(&totalSize) != B_OK)
								ASSERT(0);

							readSize = upFile.Read(readBuffer,
								sizeof(readBuffer));
							while (readSize > 0) {
								body.Write(readBuffer, readSize);
								sent += readSize;
								if (fListener != NULL)
									fListener->UploadProgress(this, sent,
										std::max((off_t)0, totalSize));
								readSize = upFile.Read(readBuffer,
									sizeof(readBuffer));
							}

							break;
						}
					case B_HTTPFORM_BUFFER:
						body.Write(currentField->Buffer(),
							currentField->BufferSize());
						break;
				}

				body.Write("\r\n", 2);
			}

			BString footer = fOptPostFields->GetMultipartFooter();
			body.Write(footer.String(), footer.Length());
		}
	} else if ((fRequestMethod == B_HTTP_POST || fRequestMethod == B_HTTP_PUT)
		&& fOptInputData != NULL) {
		announced = fOptInputDataSize;

		// If the input data is seekable, we rewind it for each new request.
		BPositionIO* seekableData
			= dynamic_cast<BPositionIO*>(fOptInputData);
		if (seekableData)
			seekableData->Seek(0, SEEK_SET);

		for (;;) {
			char outputTempBuffer[kHttpBufferSize];
			ssize_t read = fOptInputData->Read(outputTempBuffer,
				sizeof(outputTempBuffer));

			if (read <= 0)
				break;

			if (fOptInputDataSize < 0) {
				// Input data size unknown, so we have to use chunked transfer
				char hexSize[18];
				// The string does not need to be NULL terminated.
				size_t hexLength = snprintf(hexSize, sizeof(hexSize), "%lx\r\n",
					read);

				body.Write(hexSize, hexLength);
				body.Write(outputTempBuffer, read);
				body.Write("\r\n", 2);
			} else {
				body.Write(outputTempBuffer, read);
			}
		}

		if (fOptInputDataSize < 0) {
			// Chunked transfer terminating sequence
			body.Write("0\r\n\r\n", 5);
			announced = body.written;
		}
	}

	return !body.failed && body.written == announced;
}


BHttpHeaders&
BHttpRequest::_ResultHeaders()
{
	return fResult.fHeaders;
}


void
BHttpRequest::_SetResultStatusCode(int32 statusCode)
{
	fResult.fStatusCode = statusCode;
}


BString&
BHttpRequest::_ResultStatusText()
{
	return fResult.fStatusString;
}


bool
BHttpRequest::_CertificateVerificationFailed(BCertificate& certificate,
	const char* message)
{
	if (fContext->HasCertificateException(certificate, fUrl))
		return true;

	if (fListener != NULL
		&& fListener->CertificateVerificationFailed(this, certificate, message)) {
		// User asked us to continue anyway, let's add a temporary exception for this certificate
		// and this origin
		fContext->AddCertificateException(certificate, fUrl);
		return true;
	}

	return false;
}


bool
BHttpRequest::_IsDefaultPort()
{
	if (fSSL && Url().Port() == 443)
		return true;
	if (!fSSL && Url().Port() == 80)
		return true;
	return false;
}
