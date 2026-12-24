/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	BHttpRequest uses a connection for several requests. This checks, with a
	server of its own, that it does so when it can, that it does not when the
	connection was closed or cannot be used again, and that the responses are
	right in either case. Then it measures many small requests.

	Exit status 0 when all was right, 1 otherwise.
*/


#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <DataIO.h>
#include <HttpRequest.h>
#include <Locker.h>
#include <OS.h>
#include <String.h>
#include <Url.h>
#include <UrlContext.h>
#include <UrlProtocolRoster.h>

using namespace BPrivate::Network;


static uint16 sPort;
static int32 sConnections;
static int32 sRequests;
static int32 sDroppedRequests;
static BString sLastRequest;
static BLocker sLastRequestLock("last request");
static int32 sFailures;


static status_t
watchdog(void*)
{
	snooze(60000000);
	printf("FAIL: still running after a minute\n");
	fflush(stdout);
	_exit(1);
	return B_OK;
}


static void
send_string(int client, const char* string)
{
	send(client, string, strlen(string), MSG_NOSIGNAL);
}


/*!	Reads a request with its body. Returns \c false when the client closed the
	connection.
*/
static bool
read_request(int client, BString& header)
{
	header = "";
	while (!header.EndsWith("\r\n\r\n")) {
		char c;
		if (recv(client, &c, 1, 0) != 1)
			return false;
		header << c;
	}

	int32 index = header.IFindFirst("\r\nContent-Length: ");
	if (index >= 0) {
		for (int32 left = atoi(header.String() + index + 18); left > 0;
				left--) {
			char c;
			if (recv(client, &c, 1, 0) != 1)
				return false;
		}
	}
	return true;
}


/*!	Serves one connection. What it answers depends on the path.
*/
static status_t
serve(void* cookie)
{
	int client = (int)(addr_t)cookie;
	BString request;
	while (read_request(client, request)) {
		atomic_add(&sRequests, 1);
		sLastRequestLock.Lock();
		sLastRequest = request;
		sLastRequestLock.Unlock();

		int32 start = request.FindFirst(' ') + 1;
		BString path;
		request.CopyInto(path, start, request.FindFirst(' ', start) - start);
		if (path.StartsWith("http://"))
			path.Remove(0, path.FindFirst('/', 7));
		const bool isHead = request.StartsWith("HEAD ");

		if (path == "/chunked") {
			send_string(client, "HTTP/1.1 200 OK\r\n"
				"Transfer-Encoding: chunked\r\n\r\n3\r\nhel\r\n2;x=y\r\nlo\r\n");
			snooze(10000);
			send_string(client, "0\r\n");
			snooze(10000);
			send_string(client, "Trailer: something\r\n\r\n");
		} else if (path == "/chunked-too-much") {
			// The rest of what nobody asked for comes too late to be noticed.
			send_string(client, "HTTP/1.1 200 OK\r\n"
				"Transfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\n"
				"HTTP/1.1 200 OK\r\n");
			if (read_request(client, request)) {
				send_string(client, "Content-Length: 4\r\n\r\nevil");
				atomic_add(&sDroppedRequests, 1);
			}
			break;
		} else if (path == "/interim") {
			send_string(client, "HTTP/1.1 103 Early Hints\r\nLink: x\r\n\r\n");
			snooze(10000);
			send_string(client, "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK"
				"\r\nContent-Length: 5\r\n\r\nhello");
		} else if (path == "/close") {
			send_string(client, "HTTP/1.1 200 OK\r\nConnection: Close\r\n"
				"Content-Length: 5\r\n\r\nhello");
			// does not really do it, the client has to know
		} else if (path == "/until-close") {
			send_string(client, "HTTP/1.1 200 OK\r\n\r\nhello");
			break;
		} else if (path == "/old") {
			send_string(client, "HTTP/1.0 200 OK\r\nContent-Length: 5\r\n\r\n"
				"hello");
		} else if (path == "/then-close") {
			send_string(client, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\n"
				"hello");
			break;
		} else if (path == "/then-drop") {
			// Closes the connection when the next request is on its way.
			send_string(client, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\n"
				"hello");
			if (read_request(client, request))
				atomic_add(&sDroppedRequests, 1);
			break;
		} else if (path == "/too-much") {
			send_string(client, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\n"
				"hello, and more");
		} else if (path == "/late-garbage") {
			send_string(client, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\n"
				"hello");
			snooze(50000);
			send_string(client, "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\n"
				"evil");
		} else if (path == "/nothing") {
			send_string(client, "HTTP/1.1 204 No Content\r\n"
				"Content-Length: 5\r\n\r\n");
		} else if (path == "/moved") {
			send_string(client, "HTTP/1.1 302 Found\r\nLocation: /hello\r\n"
				"Content-Length: 4\r\n\r\ngone");
		} else if (path == "/secret") {
			if (request.IFindFirst("\r\nAuthorization: Basic dTpw\r\n") >= 0) {
				send_string(client, "HTTP/1.1 200 OK\r\n"
					"Content-Length: 5\r\n\r\nhello");
			} else {
				send_string(client, "HTTP/1.1 401 Unauthorized\r\n"
					"WWW-Authenticate: Basic realm=\"x\"\r\n"
					"Content-Length: 0\r\n\r\n");
			}
		} else if (path == "/broken") {
			send_string(client, "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n"
				"hello");
			break;
		} else if (path == "/silent") {
			break;
		} else {
			send_string(client, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\n");
			if (!isHead)
				send_string(client, "hello");
		}
	}
	close(client);
	return B_OK;
}


static status_t
listener(void* cookie)
{
	int socket = (int)(addr_t)cookie;
	while (true) {
		int client = accept(socket, NULL, NULL);
		if (client < 0)
			return B_ERROR;
		atomic_add(&sConnections, 1);
		resume_thread(spawn_thread(&serve, "connection", B_NORMAL_PRIORITY,
			(void*)(addr_t)client));
	}
}


struct Response {
	status_t	status;
	int32		code;
	BString		body;
};


static Response
request(const char* path, BUrlContext* context = NULL,
	const char* method = NULL, const char* postData = NULL,
	const char* host = "127.0.0.1", BHttpHeaders* headers = NULL)
{
	BString url;
	url.SetToFormat("http://%s:%d%s", host, sPort, path);
	BMallocIO output;
	BHttpRequest* http = dynamic_cast<BHttpRequest*>(
		BUrlProtocolRoster::MakeRequest(BUrl(url, true), &output, NULL,
			context));
	http->SetTimeout(5000000);
	http->SetUserName("u");
	http->SetPassword("p");
	if (method != NULL)
		http->SetMethod(method);
	if (headers != NULL)
		http->SetHeaders(*headers);
	if (postData != NULL) {
		http->AdoptInputData(new BMemoryIO(postData, strlen(postData)),
			strlen(postData));
	}
	wait_for_thread(http->Run(), NULL);

	Response response;
	response.status = http->Status();
	response.code
		= static_cast<const BHttpResult&>(http->Result()).StatusCode();
	response.body.SetTo((const char*)output.Buffer(), output.BufferLength());
	delete http;
	return response;
}


/*!	Makes a request and another one after it, and checks how many connections
	that took.
*/
static void
check(const char* path, int32 wantedConnections, const char* wantedBody = "hello",
	int32 wantedCode = 200, status_t wantedStatus = B_OK,
	BUrlContext* context = NULL, const char* method = NULL)
{
	BReference<BUrlContext> newContext;
	if (context == NULL) {
		// without connections from an earlier check
		newContext.SetTo(new BUrlContext, true);
		context = newContext;
	}

	const int32 before = sConnections;
	Response first = request(path, context, method);
	snooze(100000);
	Response second = request("/hello", context);
	const int32 connections = sConnections - before;

	bool good = first.status == wantedStatus && first.code == wantedCode
		&& first.body == wantedBody && second.status == B_OK
		&& second.code == 200 && second.body == "hello"
		&& connections == wantedConnections;
	printf("%s: %s %s, then another\n", good ? "ok  " : "FAIL",
		method != NULL ? method : "GET", path);
	if (good)
		return;

	sFailures++;
	printf("      %s, code %d, \"%s\"; then %s, code %d, \"%s\"; "
		"%d connections instead of %d\n", strerror(first.status),
		(int)first.code, first.body.String(), strerror(second.status),
		(int)second.code, second.body.String(), (int)connections,
		(int)wantedConnections);
}


static void
check(bool good, const char* what)
{
	printf("%s: %s\n", good ? "ok  " : "FAIL", what);
	if (!good)
		sFailures++;
}


/*!	Whether programs that are started now would get one of our connections.
*/
static bool
are_connections_inherited()
{
	for (int fd = 0; fd < 256; fd++) {
		sockaddr_in peer;
		socklen_t length = sizeof(peer);
		if (getpeername(fd, (sockaddr*)&peer, &length) == 0
			&& peer.sin_family == AF_INET && peer.sin_port == htons(sPort)
			&& (fcntl(fd, F_GETFD) & FD_CLOEXEC) == 0) {
			return true;
		}
	}
	return false;
}


static status_t
request_thread(void* cookie)
{
	BUrlContext* context = (BUrlContext*)cookie;
	static const char* const kPaths[] = { "/hello", "/chunked", "/then-close",
		"/then-drop", "/close", "/moved" };
	int32 failures = 0;
	for (int32 i = 0; i < 60; i++) {
		const char* path = kPaths[(i + find_thread(NULL)) % 6];
		const bigtime_t start = system_time();
		Response response = request(path, context);
		if (response.status != B_OK || response.body != "hello") {
			printf("      %s: %s, code %d, \"%s\" after %d ms\n", path,
				strerror(response.status), (int)response.code,
				response.body.String(),
				(int)((system_time() - start) / 1000));
			failures++;
		}
	}
	return failures;
}


static void
measure()
{
	BReference<BUrlContext> context(new BUrlContext, true);
	BHttpHeaders headers;
	headers.AddHeader("Connection", "close");
	for (int32 i = 0; i < 2; i++) {
		bigtime_t start = system_time();
		for (int32 k = 0; k < 200; k++) {
			request("/hello", context, NULL, NULL, "127.0.0.1",
				i == 0 ? &headers : NULL);
		}
		printf("200 small files, %s: %.1f ms\n", i == 0
			? "each on a new connection" : "on one connection",
			(system_time() - start) / 1000.0);
	}
}


int
main()
{
	disable_debugger(1);
	resume_thread(spawn_thread(&watchdog, "watchdog", B_NORMAL_PRIORITY,
		NULL));

	int socket = ::socket(AF_INET, SOCK_STREAM, 0);
	sockaddr_in address;
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	socklen_t length = sizeof(address);
	if (socket < 0 || bind(socket, (sockaddr*)&address, length) != 0
		|| listen(socket, 20) != 0
		|| getsockname(socket, (sockaddr*)&address, &length) != 0) {
		perror("listener");
		return 1;
	}
	sPort = ntohs(address.sin_port);
	resume_thread(spawn_thread(&listener, "listener", B_NORMAL_PRIORITY,
		(void*)(addr_t)socket));

	check("/hello", 1);
	check("/hello", 1, "", 200, B_OK, NULL, "HEAD");
	check("/chunked", 1);
	check("/interim", 1);
	check("/nothing", 1, "", 204);
	check("/moved", 1);
	check("/close", 2);
	check("/until-close", 2);
	check("/old", 2);
	check("/then-close", 2);
	check("/then-drop", 2);
	check(sDroppedRequests == 1, "the last one was sent twice");
	check("/too-much", 2, "hello, and more");
	check("/chunked-too-much", 2);
	check("/late-garbage", 2);
	check("/broken", 2, "hello", 200, B_IO_ERROR);
	check("/silent", 2, "", 0, B_IO_ERROR);

	// authentication: asked for it once, and used from then on
	{
		BReference<BUrlContext> context(new BUrlContext, true);
		int32 connections = sConnections;
		int32 requests = sRequests;
		Response response = request("/secret", context);
		check(response.code == 200 && response.body == "hello"
			&& sConnections == connections + 1 && sRequests == requests + 2,
			"401, then the same with credentials on the same connection");
	}

	// Requests that change something are never repeated.
	{
		BReference<BUrlContext> context(new BUrlContext, true);
		int32 connections = sConnections;
		request("/then-drop", context);
		int32 dropped = sDroppedRequests;
		Response response = request("/hello", context, "POST", "some data");
		check(response.code == 200 && sConnections == connections + 2
			&& sDroppedRequests == dropped, "POST uses a new connection");
		request("/hello", context);
		check(sConnections == connections + 2,
			"which the next request can use");
	}

	// The caller knows better.
	{
		BReference<BUrlContext> context(new BUrlContext, true);
		BHttpHeaders headers;
		headers.AddHeader("Connection", "close");
		int32 connections = sConnections;
		request("/hello", context, NULL, NULL, "127.0.0.1", &headers);
		request("/hello", context);
		check(sConnections == connections + 2,
			"\"Connection: close\" set by the caller");
	}

	// contexts
	{
		BReference<BUrlContext> context(new BUrlContext, true);
		BReference<BUrlContext> other(new BUrlContext, true);
		int32 connections = sConnections;
		request("/hello", context);
		request("/hello", other);
		check(sConnections == connections + 2,
			"contexts don't share connections");
	}

	check(!are_connections_inherited(),
		"other programs don't inherit connections");

	// The child of a fork() has a copy of the connection.
	{
		BReference<BUrlContext> context(new BUrlContext, true);
		int32 connections = sConnections;
		request("/hello", context);
		pid_t child = fork();
		if (child == 0) {
			bool good = request("/hello", context).body == "hello";
			context.Unset();
			_exit(good ? 0 : 1);
				// (not exit(), which deletes the semaphores of the parent)
		}
		int status = -1;
		waitpid(child, &status, 0);
		check(child > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0
			&& sConnections == connections + 2,
			"a forked process opens its own connection");
		check(request("/hello", context).body == "hello"
			&& sConnections == connections + 2,
			"and leaves that of its parent alone");
	}

	// a proxy
	{
		BReference<BUrlContext> context(new BUrlContext, true);
		context->SetProxy("127.0.0.1", sPort);
		int32 connections = sConnections;
		Response first = request("/hello", context, NULL, NULL, "one.invalid");
		BString firstRequest = sLastRequest;
		Response second = request("/hello", context, NULL, NULL,
			"two.invalid");
		check(first.body == "hello" && second.body == "hello"
			&& firstRequest.StartsWith("GET http://one.invalid")
			&& sLastRequest.StartsWith("GET http://two.invalid")
			&& sConnections == connections + 1,
			"a proxy gets requests to several servers on one connection");

		context->SetProxy("", 0);
		request("/hello", context);
		check(sConnections == connections + 2
			&& sLastRequest.StartsWith("GET /hello"),
			"not used without the proxy");
	}

	// many at once
	{
		BReference<BUrlContext> context(new BUrlContext, true);
		thread_id threads[6];
		for (int32 i = 0; i < 6; i++) {
			threads[i] = spawn_thread(&request_thread, "requests",
				B_NORMAL_PRIORITY, context.Get());
			resume_thread(threads[i]);
		}
		status_t failures = 0;
		for (int32 i = 0; i < 6; i++) {
			status_t result;
			wait_for_thread(threads[i], &result);
			failures += result;
		}
		check(failures == 0, "360 requests from 6 threads");
	}

	// stopping
	{
		BReference<BUrlContext> context(new BUrlContext, true);
		for (int32 i = 0; i < 100; i++) {
			BString url;
			url.SetToFormat("http://127.0.0.1:%d/chunked", sPort);
			BMallocIO output;
			BUrlRequest* http = BUrlProtocolRoster::MakeRequest(
				BUrl(url, true), &output, NULL, context);
			http->Run();
			snooze(i * 500);
			http->Stop();
			delete http;
		}
		check(request("/hello", context).body == "hello",
			"100 requests stopped at some time");
	}

	measure();
	printf("%s\n", sFailures == 0 ? "PASS" : "FAIL");
	fflush(stdout);
	_exit(sFailures == 0 ? 0 : 1);
		// the listener is still waiting
}
