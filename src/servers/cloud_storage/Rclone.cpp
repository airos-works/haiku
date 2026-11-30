/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "Rclone.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <Directory.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <StringList.h>
#include <image.h>

#include <Json.h>

#include "Json.h"


extern char** environ;


struct wait_info {
	thread_id	team;
	BMessenger	target;
	uint32		what;
	int32		generation;
};


/*!	A port of the loopback interface that nothing listens on right now. */
static uint16
free_port()
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return 0;
	sockaddr_in address;
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	socklen_t length = sizeof(address);
	uint16 port = 0;
	if (bind(fd, (sockaddr*)&address, sizeof(address)) == 0
		&& getsockname(fd, (sockaddr*)&address, &length) == 0) {
		port = ntohs(address.sin_port);
	}
	close(fd);
	return port;
}


static BString
random_password()
{
	uint8 bytes[24];
	memset(bytes, 0, sizeof(bytes));
	int fd = open("/dev/urandom", O_RDONLY);
	ssize_t bytesRead = fd >= 0 ? read(fd, bytes, sizeof(bytes)) : -1;
	if (fd >= 0)
		close(fd);
	if (bytesRead != (ssize_t)sizeof(bytes)) {
		// better than nothing; the port is only on the loopback interface
		for (size_t i = 0; i < sizeof(bytes); i++)
			bytes[i] = (uint8)(system_time() >> (i % 7)) ^ (uint8)rand();
	}
	BString password;
	for (size_t i = 0; i < sizeof(bytes); i++) {
		char hex[4];
		snprintf(hex, sizeof(hex), "%02x", bytes[i]);
		password << hex;
	}
	return password;
}


static BString
base64(const BString& text)
{
	static const char kAlphabet[]
		= "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	BString result;
	const uint8* data = (const uint8*)text.String();
	int32 length = text.Length();
	for (int32 i = 0; i < length; i += 3) {
		uint32 block = data[i] << 16;
		if (i + 1 < length)
			block |= data[i + 1] << 8;
		if (i + 2 < length)
			block |= data[i + 2];
		result.Append(kAlphabet[(block >> 18) & 63], 1);
		result.Append(kAlphabet[(block >> 12) & 63], 1);
		result.Append(i + 1 < length ? kAlphabet[(block >> 6) & 63] : '=', 1);
		result.Append(i + 2 < length ? kAlphabet[block & 63] : '=', 1);
	}
	return result;
}


Rclone::Rclone()
	:
	fPort(0),
	fTeam(-1),
	fWaiter(-1),
	fExitMessage(0),
	fGeneration(0)
{
}


Rclone::~Rclone()
{
	Stop();
}


void
Rclone::SetTo(const BPath& settings, const BPath& cache)
{
	fSettings = settings;
	fCache = cache;
}


BString
Rclone::ConfigPath() const
{
	BString path(fSettings.Path());
	return path << "/rclone.conf";
}


BString
Rclone::LogPath() const
{
	BString path(fSettings.Path());
	return path << "/rclone.log";
}


BString
Rclone::WorkDirectory() const
{
	BString path(fSettings.Path());
	return path << "/bisync";
}


/*!	rclone is a package of its own (bin/rclone); a build the user put in a
	non-packaged directory wins, as for any command.
*/
bool
Rclone::FindBinary(BString& _path)
{
	static const directory_which kDirectories[] = {
		B_USER_NONPACKAGED_BIN_DIRECTORY,
		B_USER_BIN_DIRECTORY,
		B_SYSTEM_NONPACKAGED_BIN_DIRECTORY,
		B_SYSTEM_BIN_DIRECTORY
	};
	for (size_t i = 0; i < sizeof(kDirectories) / sizeof(kDirectories[0]);
			i++) {
		BPath path;
		if (find_directory(kDirectories[i], &path) != B_OK
			|| path.Append("rclone") != B_OK) {
			continue;
		}
		if (access(path.Path(), X_OK) == 0) {
			_path = path.Path();
			return true;
		}
	}
	return false;
}


bool
Rclone::IsRunning() const
{
	if (fTeam < 0)
		return false;
	team_info info;
	return get_team_info(fTeam, &info) == B_OK;
}


status_t
Rclone::Start(const BMessenger& target, uint32 exitMessage, BString& _error)
{
	Stop();

	BString binary;
	if (!FindBinary(binary)) {
		_error = "rclone";
		return B_ENTRY_NOT_FOUND;
	}

	// Only the user may enter: the configuration holds the accounts' tokens.
	create_directory(fSettings.Path(), 0700);
	chmod(fSettings.Path(), 0700);
	create_directory(fCache.Path(), 0700);
	create_directory(WorkDirectory().String(), 0700);

	// A daemon that outlived its server (the server crashed or was killed):
	// it is in the way of nothing, but it is nobody's any more.
	BString teamPath(fSettings.Path());
	teamPath << "/rcd.team";
	FILE* teamFile = fopen(teamPath.String(), "r");
	if (teamFile != NULL) {
		int32 team = -1;
		team_info info;
		if (fscanf(teamFile, "%" B_SCNd32, &team) == 1 && team > 0
			&& get_team_info(team, &info) == B_OK
			&& strstr(info.args, "rclone") != NULL
			&& strstr(info.args, " rcd") != NULL) {
			kill_team(team);
		}
		fclose(teamFile);
		unlink(teamPath.String());
	}

	fPort = free_port();
	if (fPort == 0) {
		_error = "no free port";
		return B_ERROR;
	}
	BString password = random_password();
	BString credentials("cloud_storage:");
	credentials << password;
	fAuthorization = base64(credentials);

	// A sync that was running when the daemon last went away left its lock
	// behind; nothing else works in this directory.
	// (the names first: a directory that changes while it is read skips
	// entries)
	BStringList locks;
	BDirectory work(WorkDirectory().String());
	BEntry entry;
	while (work.GetNextEntry(&entry) == B_OK) {
		BPath path;
		if (entry.GetPath(&path) == B_OK
			&& BString(path.Leaf()).EndsWith(".lck")) {
			locks.Add(path.Path());
		}
	}
	for (int32 i = 0; i < locks.CountStrings(); i++)
		unlink(locks.StringAt(i).String());

	BString address("127.0.0.1:");
	address << (int32)fPort;
	BString config = ConfigPath();
	BString log = LogPath();
	const char* args[] = {
		binary.String(), "rcd",
		"--rc-addr", address.String(),
		"--config", config.String(),
		"--cache-dir", fCache.Path(),
		"--log-file", log.String(),
		"--log-level", "INFO",
		"--log-file-max-size", "2M",
		"--log-file-max-backups", "1",
		"--rc-job-expire-duration", "10m",
		NULL
	};
	int argc = sizeof(args) / sizeof(args[0]) - 1;

	// The password travels in the environment, where "ps" does not show it.
	int32 count = 0;
	while (environ[count] != NULL)
		count++;
	const char** environment = new const char*[count + 3];
	int32 used = 0;
	for (int32 i = 0; i < count; i++) {
		if (strncmp(environ[i], "RCLONE_RC_", 10) != 0)
			environment[used++] = environ[i];
	}
	BString user("RCLONE_RC_USER=cloud_storage");
	BString pass("RCLONE_RC_PASS=");
	pass << password;
	environment[used++] = user.String();
	environment[used++] = pass.String();
	environment[used] = NULL;

	fTeam = load_image(argc, args, environment);
	delete[] environment;
	if (fTeam < 0) {
		_error = strerror(fTeam);
		status_t error = fTeam;
		fTeam = -1;
		return error;
	}
	// A daemon of the server's: it must not stop with a Terminal the server
	// may have been started from.
	setpgid(fTeam, fTeam);
	teamFile = fopen(teamPath.String(), "w");
	if (teamFile != NULL) {
		fprintf(teamFile, "%" B_PRId32 "\n", fTeam);
		fclose(teamFile);
	}

	wait_info* info = new wait_info;
	info->team = fTeam;
	info->target = fTarget = target;
	info->what = fExitMessage = exitMessage;
	info->generation = ++fGeneration;
	fWaiter = spawn_thread(_WaitThread, "rclone waiter", B_NORMAL_PRIORITY,
		info);
	resume_thread(fTeam);
	if (fWaiter >= 0)
		resume_thread(fWaiter);
	else
		delete info;

	// It answers within a second; a first start writes its configuration.
	bigtime_t end = system_time() + 20000000;
	while (system_time() < end) {
		snooze(150000);
		if (!IsRunning())
			break;
		BMessage reply;
		if (Call("core/version", "{}", reply, 2000000) == B_OK) {
			fVersion = JsonString(reply, "version");
			return B_OK;
		}
	}
	_error = IsRunning() ? "rclone does not answer" : "rclone exited";
	Stop();
	return B_ERROR;
}


void
Rclone::Stop()
{
	// The waiter of this daemon must not report an exit we asked for.
	fGeneration++;
	if (fTeam < 0)
		return;
	if (IsRunning()) {
		BMessage reply;
		Call("core/quit", "{}", reply, 2000000);
		for (int i = 0; i < 30 && IsRunning(); i++)
			snooze(100000);
		if (IsRunning())
			kill_team(fTeam);
	}
	fTeam = -1;
	BString teamPath(fSettings.Path());
	teamPath << "/rcd.team";
	unlink(teamPath.String());
}


status_t
Rclone::_WaitThread(void* data)
{
	wait_info* info = (wait_info*)data;
	status_t result;
	wait_for_thread(info->team, &result);
	BMessage message(info->what);
	message.AddInt32("team", info->team);
	message.AddInt32("generation", info->generation);
	message.AddInt32("result", result);
	info->target.SendMessage(&message);
	delete info;
	return B_OK;
}


static bool
write_all(int fd, const char* data, size_t length)
{
	while (length > 0) {
		ssize_t written = send(fd, data, length, 0);
		if (written < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		data += written;
		length -= written;
	}
	return true;
}


status_t
Rclone::Call(const char* method, const BString& json, BMessage& _reply,
	bigtime_t timeout) const
{
	_reply.MakeEmpty();

	if (fPort == 0)
		return B_NO_INIT;
	sockaddr_in address;
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_port = htons(fPort);
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return errno;
	timeval tv;
	tv.tv_sec = timeout / 1000000;
	tv.tv_usec = timeout % 1000000;
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	if (connect(fd, (sockaddr*)&address, sizeof(address)) != 0) {
		status_t error = errno;
		close(fd);
		return error;
	}

	// HTTP/1.0: the answer is not chunked and ends with the connection.
	BString request;
	request << "POST /" << method << " HTTP/1.0\r\n"
		"Host: localhost\r\n"
		"Authorization: Basic " << fAuthorization << "\r\n"
		"Content-Type: application/json\r\n"
		"Content-Length: " << json.Length() << "\r\n"
		"\r\n" << json;
	if (!write_all(fd, request.String(), request.Length())) {
		status_t error = errno;
		close(fd);
		return error;
	}

	BString response;
	char buffer[16384];
	while (true) {
		ssize_t bytesRead = recv(fd, buffer, sizeof(buffer), 0);
		if (bytesRead < 0) {
			if (errno == EINTR)
				continue;
			status_t error = errno;
			close(fd);
			return error == B_OK ? B_IO_ERROR : error;
		}
		if (bytesRead == 0)
			break;
		response.Append(buffer, bytesRead);
	}
	close(fd);

	// CLOUD_STORAGE_DEBUG=1 cloud_storage_server: the calls on stderr
	static const bool sDebug = getenv("CLOUD_STORAGE_DEBUG") != NULL;
	if (sDebug) {
		fprintf(stderr, "rc %s %s\n-> %.600s\n", method, json.String(),
			response.String());
	}

	int status = 0;
	if (sscanf(response.String(), "HTTP/%*d.%*d %d", &status) != 1)
		return B_BAD_DATA;
	int32 body = response.FindFirst("\r\n\r\n");
	if (body < 0)
		return B_BAD_DATA;
	const char* text = response.String() + body + 4;
	if (*text != '\0' && BJson::Parse(text, _reply) != B_OK)
		return B_BAD_DATA;
	return status == 200 ? B_OK : B_ERROR;
}
