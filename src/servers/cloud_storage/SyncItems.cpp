/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "SyncItems.h"

#include <errno.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include <DataIO.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <Json.h>
#include <Key.h>
#include <KeyStore.h>
#include <Messenger.h>
#include <Node.h>
#include <Roster.h>
#include <fs_attr.h>

#include <MountServer.h>
#include <md5.h>


static const uint32 kBundleWhat = 'SSbd';
// What a bundle may hold: settings, not documents.
static const int32 kMaxFiles = 20000;
static const off_t kMaxBytes = 256 * 1024 * 1024;
static const char* const kResultName = ".result";


// #pragma mark - globs


static void
split_path(const char* path, std::vector<std::string>& _parts)
{
	_parts.clear();
	std::string part;
	for (const char* c = path; ; c++) {
		if (*c == '/' || *c == '\0') {
			if (!part.empty())
				_parts.push_back(part);
			part.clear();
			if (*c == '\0')
				break;
		} else
			part += *c;
	}
}


static bool
match_parts(const std::vector<std::string>& pattern, size_t p,
	const std::vector<std::string>& path, size_t i)
{
	while (p < pattern.size()) {
		if (pattern[p] == "**") {
			// any number of folders, none included
			for (size_t skip = i; skip <= path.size(); skip++) {
				if (match_parts(pattern, p + 1, path, skip))
					return true;
			}
			return false;
		}
		if (i >= path.size()
			|| fnmatch(pattern[p].c_str(), path[i].c_str(), 0) != 0) {
			return false;
		}
		p++;
		i++;
	}
	return i == path.size();
}


// "Mail/<star>.json" and "SummitModern/Extensions/<star><star>": a star
// stays within a folder, two stand for any number of folders.
static bool
glob_matches(const char* pattern, const char* path)
{
	std::vector<std::string> patternParts;
	std::vector<std::string> pathParts;
	split_path(pattern, patternParts);
	split_path(path, pathParts);
	return match_parts(patternParts, 0, pathParts, 0);
}


/*!	The folders of a pattern before its first wildcard: where to look. */
static BString
literal_prefix(const char* pattern)
{
	std::vector<std::string> parts;
	split_path(pattern, parts);
	BString prefix;
	for (size_t i = 0; i + 1 < parts.size(); i++) {
		if (parts[i].find_first_of("*?[") != std::string::npos)
			break;
		if (!prefix.IsEmpty())
			prefix << "/";
		prefix << parts[i].c_str();
	}
	return prefix;
}


/*!	A path that a bundle may name: relative, without ".." or ".". */
static bool
is_safe_path(const char* path)
{
	if (path == NULL || path[0] == '\0' || path[0] == '/')
		return false;
	std::vector<std::string> parts;
	split_path(path, parts);
	if (parts.empty())
		return false;
	for (size_t i = 0; i < parts.size(); i++) {
		if (parts[i] == ".." || parts[i] == ".")
			return false;
	}
	return true;
}


// #pragma mark - JSON members


struct JsonMember {
	BString	key;
	int32	start;
	int32	end;
};


static int32
skip_space(const char* text, int32 length, int32 at)
{
	while (at < length && strchr(" \t\r\n", text[at]) != NULL)
		at++;
	return at;
}


static int32
skip_string(const char* text, int32 length, int32 at, BString* _value)
{
	// at is on the opening quote
	at++;
	while (at < length && text[at] != '"') {
		if (text[at] == '\\') {
			if (_value != NULL && at + 1 < length)
				_value->Append(text + at, 2);
			at += 2;
			continue;
		}
		if (_value != NULL)
			_value->Append(text[at], 1);
		at++;
	}
	return at < length ? at + 1 : -1;
}


static int32
skip_value(const char* text, int32 length, int32 at)
{
	if (at >= length)
		return -1;
	if (text[at] == '"')
		return skip_string(text, length, at, NULL);
	if (text[at] == '{' || text[at] == '[') {
		int32 depth = 0;
		while (at < length) {
			char c = text[at];
			if (c == '"') {
				at = skip_string(text, length, at, NULL);
				if (at < 0)
					return -1;
				continue;
			}
			if (c == '{' || c == '[')
				depth++;
			else if (c == '}' || c == ']') {
				if (--depth == 0)
					return at + 1;
			}
			at++;
		}
		return -1;
	}
	while (at < length && strchr(",}] \t\r\n", text[at]) == NULL)
		at++;
	return at;
}


/*!	The members of the JSON object \a text, with where each is ("key":
	value). false for anything but an object.
*/
static bool
json_members(const BString& text, std::vector<JsonMember>& _members)
{
	_members.clear();
	const char* string = text.String();
	int32 length = text.Length();
	int32 at = skip_space(string, length, 0);
	if (at >= length || string[at] != '{')
		return false;
	at = skip_space(string, length, at + 1);
	if (at < length && string[at] == '}')
		return skip_space(string, length, at + 1) == length;
	while (at < length) {
		if (string[at] != '"')
			return false;
		JsonMember member;
		member.start = at;
		at = skip_string(string, length, at, &member.key);
		if (at < 0)
			return false;
		at = skip_space(string, length, at);
		if (at >= length || string[at] != ':')
			return false;
		at = skip_value(string, length, skip_space(string, length, at + 1));
		if (at < 0)
			return false;
		member.end = at;
		_members.push_back(member);
		at = skip_space(string, length, at);
		if (at < length && string[at] == ',') {
			at = skip_space(string, length, at + 1);
			continue;
		}
		if (at < length && string[at] == '}')
			return skip_space(string, length, at + 1) == length;
		return false;
	}
	return false;
}


static BString
member_text(const BString& text, const JsonMember& member)
{
	BString result;
	text.CopyInto(result, member.start, member.end - member.start);
	return result;
}


/*!	JSON without the white space between its tokens: the same settings
	written by two programs (or pretty-printed or not) are the same then.
	Text that is not JSON comes out as it went in, but for white space.
*/
static BString
json_minified(const BString& text)
{
	BString result;
	const char* string = text.String();
	int32 length = text.Length();
	char* out = result.LockBuffer(length + 1);
	int32 count = 0;
	bool inString = false;
	for (int32 i = 0; i < length; i++) {
		char c = string[i];
		if (inString) {
			out[count++] = c;
			if (c == '\\' && i + 1 < length)
				out[count++] = string[++i];
			else if (c == '"')
				inString = false;
			continue;
		}
		if (c == '"')
			inString = true;
		else if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
			continue;
		out[count++] = c;
	}
	out[count] = '\0';
	result.UnlockBuffer(count);
	return result;
}


static bool
is_json_path(const char* path)
{
	return BString(path).EndsWith(".json");
}


/*!	\a text without the members named in \a keys; what is not a JSON object
	stays as it is.
*/
static BString
json_without(const BString& text, const BStringList& keys)
{
	std::vector<JsonMember> members;
	if (!json_members(text, members))
		return text;
	BString result("{");
	bool first = true;
	for (size_t i = 0; i < members.size(); i++) {
		if (keys.HasString(members[i].key))
			continue;
		if (!first)
			result << ",";
		result << member_text(text, members[i]);
		first = false;
	}
	result << "}";
	return result;
}


/*!	\a incoming with the members named in \a keys as \a local has them. */
static BString
json_merged(const BString& incoming, const BString& local,
	const BStringList& keys)
{
	std::vector<JsonMember> in;
	if (!json_members(incoming, in))
		return incoming;
	std::vector<JsonMember> here;
	bool haveLocal = json_members(local, here);
	BString result("{");
	bool first = true;
	for (size_t i = 0; i < in.size(); i++) {
		if (keys.HasString(in[i].key))
			continue;
		if (!first)
			result << ",";
		result << member_text(incoming, in[i]);
		first = false;
	}
	for (size_t i = 0; haveLocal && i < here.size(); i++) {
		if (!keys.HasString(here[i].key))
			continue;
		if (!first)
			result << ",";
		result << member_text(local, here[i]);
		first = false;
	}
	result << "}";
	return result;
}


// #pragma mark - SyncItemDefinition


SyncItemDefinition::SyncItemDefinition()
	:
	policy(kSyncPolicySync),
	base(B_USER_SETTINGS_DIRECTORY),
	exporter(false)
{
}


BPath
SyncItemDefinition::BasePath() const
{
	BPath path;
	find_directory(base, &path);
	return path;
}


bool
SyncItemDefinition::Matches(const char* relativePath) const
{
	bool included = false;
	for (int32 i = 0; i < include.CountStrings() && !included; i++)
		included = glob_matches(include.StringAt(i), relativePath);
	if (!included)
		return false;
	for (int32 i = 0; i < exclude.CountStrings(); i++) {
		if (glob_matches(exclude.StringAt(i), relativePath))
			return false;
	}
	return true;
}


bool
SyncItemDefinition::IsKeptLocal(const char* relativePath,
	BStringList* _keys) const
{
	BMessage entry;
	for (int32 i = 0; keepLocal.FindMessage("file", i, &entry) == B_OK; i++) {
		if (!glob_matches(entry.GetString("path", ""), relativePath))
			continue;
		if (_keys != NULL) {
			_keys->MakeEmpty();
			const char* key;
			for (int32 j = 0; entry.FindString("keys", j, &key) == B_OK; j++)
				_keys->Add(key);
		}
		return true;
	}
	return false;
}


// #pragma mark - loading definitions


static void
json_strings(const BMessage& json, const char* key, BStringList& _list)
{
	_list.MakeEmpty();
	BMessage array;
	if (json.FindMessage(key, &array) != B_OK) {
		const char* single;
		if (json.FindString(key, &single) == B_OK)
			_list.Add(single);
		return;
	}
	for (int32 i = 0; ; i++) {
		BString name;
		name << i;
		const char* value;
		if (array.FindString(name.String(), &value) != B_OK)
			break;
		_list.Add(value);
	}
}


static SyncItemDefinition*
parse_definition(const char* path)
{
	BFile file(path, B_READ_ONLY);
	off_t size;
	if (file.InitCheck() != B_OK || file.GetSize(&size) != B_OK
		|| size <= 0 || size > 256 * 1024) {
		return NULL;
	}
	BString text;
	char* buffer = text.LockBuffer(size + 1);
	ssize_t bytesRead = file.Read(buffer, size);
	text.UnlockBuffer(bytesRead > 0 ? bytesRead : 0);

	BMessage json;
	if (BJson::Parse(text, json) != B_OK)
		return NULL;

	SyncItemDefinition* item = new SyncItemDefinition;
	item->source = path;
	item->id = json.GetString("id", "");
	item->name = json.GetString("name", item->id.String());
	item->description = json.GetString("description", "");
	item->signature = json.GetString("signature", "");
	json_strings(json, "running", item->running);
	if (!item->signature.IsEmpty() && !item->running.HasString(item->signature)
		&& !json.GetBool("runs_always", false)) {
		item->running.Add(item->signature);
	}
	item->policy = strcmp(json.GetString("policy", "sync"), "seed") == 0
		? kSyncPolicySeed : kSyncPolicySync;
	if (strcmp(json.GetString("base", "settings"), "home") == 0)
		item->base = B_USER_DIRECTORY;
	json_strings(json, "files", item->include);
	json_strings(json, "exclude", item->exclude);
	json_strings(json, "present", item->present);
	item->exporter = json.GetBool("exporter", false);
	item->handler = json.GetString("handler", "");

	BMessage keep;
	if (json.FindMessage("keep_local", &keep) == B_OK) {
		char* name;
		type_code type;
		for (int32 i = 0; keep.GetInfo(B_MESSAGE_TYPE, i, &name, &type)
				== B_OK; i++) {
			BStringList keys;
			json_strings(keep, name, keys);
			BMessage entry;
			entry.AddString("path", name);
			for (int32 j = 0; j < keys.CountStrings(); j++)
				entry.AddString("keys", keys.StringAt(j));
			item->keepLocal.AddMessage("file", &entry);
		}
	}

	BMessage keys;
	if (json.FindMessage("keys", &keys) == B_OK) {
		BMessage key;
		for (int32 i = 0; ; i++) {
			BString name;
			name << i;
			if (keys.FindMessage(name.String(), &key) != B_OK)
				break;
			BMessage spec;
			spec.AddString("keyring", key.GetString("keyring", ""));
			spec.AddString("identifier", key.GetString("identifier", "*"));
			spec.AddString("secondary", key.GetString("secondary", "*"));
			item->keys.AddMessage("key", &spec);
		}
	}

	bool usable = !item->id.IsEmpty() && is_safe_path(item->id.String())
		&& item->id.FindFirst('/') < 0
		&& (item->exporter ? !item->signature.IsEmpty()
			: item->handler.IsEmpty()
				? !item->include.IsEmpty() || item->keys.HasMessage("key")
				: item->handler == "network_shares");
	for (int32 i = 0; usable && i < item->include.CountStrings(); i++)
		usable = is_safe_path(item->include.StringAt(i));
	if (!usable) {
		delete item;
		return NULL;
	}
	return item;
}


static int
compare_items(const SyncItemDefinition* a, const SyncItemDefinition* b)
{
	return strcasecmp(a->name.String(), b->name.String());
}


void
LoadSyncItems(SyncItemList& items)
{
	items.MakeEmpty();
	// system first: what the user and non-packaged folders have replaces it
	static const directory_which kDirectories[] = {
		B_SYSTEM_DATA_DIRECTORY,
		B_SYSTEM_NONPACKAGED_DATA_DIRECTORY,
		B_USER_DATA_DIRECTORY,
		B_USER_NONPACKAGED_DATA_DIRECTORY
	};
	for (size_t i = 0; i < sizeof(kDirectories) / sizeof(kDirectories[0]);
			i++) {
		BPath path;
		if (find_directory(kDirectories[i], &path) != B_OK
			|| path.Append("settings_sync") != B_OK) {
			continue;
		}
		BDirectory directory(path.Path());
		BEntry entry;
		while (directory.GetNextEntry(&entry, true) == B_OK) {
			BPath file;
			if (entry.GetPath(&file) != B_OK
				|| !BString(file.Leaf()).EndsWith(".json")) {
				continue;
			}
			SyncItemDefinition* item = parse_definition(file.Path());
			if (item == NULL) {
				fprintf(stderr, "cloud_storage_server: %s is not a settings "
					"sync definition\n", file.Path());
				continue;
			}
			for (int32 j = 0; j < items.CountItems(); j++) {
				if (items.ItemAt(j)->id == item->id) {
					delete items.RemoveItemAt(j);
					break;
				}
			}
			items.AddItem(item);
		}
	}
	items.SortItems(compare_items);
}


// #pragma mark - collecting files


struct FileInfo {
	BString		relative;
	BString		absolute;
	struct stat	st;
};


static bool
prefix_matches(const std::vector<std::string>& pattern, size_t p,
	const std::vector<std::string>& path, size_t i)
{
	// whether files below the folder \a path can match \a pattern
	while (i < path.size()) {
		if (p >= pattern.size())
			return false;
		if (pattern[p] == "**")
			return true;
		// the last part of a pattern names files, not folders
		if (p + 1 == pattern.size())
			return false;
		if (fnmatch(pattern[p].c_str(), path[i].c_str(), 0) != 0)
			return false;
		p++;
		i++;
	}
	return true;
}


/*!	Whether a walk has to look into the folder \a relative at all: the
	caches of a browser profile are big.
*/
static bool
may_contain(const SyncItemDefinition* item, const BString& relative)
{
	if (item == NULL)
		return true;
	std::vector<std::string> path;
	split_path(relative.String(), path);
	bool wanted = false;
	for (int32 i = 0; i < item->include.CountStrings() && !wanted; i++) {
		std::vector<std::string> pattern;
		split_path(item->include.StringAt(i), pattern);
		wanted = prefix_matches(pattern, 0, path, 0);
	}
	if (!wanted)
		return false;
	BString inside(relative);
	inside << "/\x01";
	for (int32 i = 0; i < item->exclude.CountStrings(); i++) {
		const char* pattern = item->exclude.StringAt(i);
		if (BString(pattern).EndsWith("/**")
			&& glob_matches(pattern, inside.String())) {
			return false;
		}
	}
	return true;
}


static status_t
walk(const BString& base, const BString& relative,
	const SyncItemDefinition* item, std::map<std::string, FileInfo>& _files,
	off_t& _bytes)
{
	BString absolute(base);
	if (!relative.IsEmpty())
		absolute << "/" << relative;
	BDirectory directory(absolute.String());
	if (directory.InitCheck() != B_OK)
		return B_OK;

	BStringList names;
	BEntry entry;
	while (directory.GetNextEntry(&entry) == B_OK) {
		char name[B_FILE_NAME_LENGTH];
		if (entry.GetName(name) == B_OK)
			names.Add(name);
	}
	for (int32 i = 0; i < names.CountStrings(); i++) {
		BString childRelative(relative);
		if (!childRelative.IsEmpty())
			childRelative << "/";
		childRelative << names.StringAt(i);
		BString childAbsolute(base);
		childAbsolute << "/" << childRelative;

		struct stat st;
		if (lstat(childAbsolute.String(), &st) != 0)
			continue;
		if (S_ISDIR(st.st_mode)) {
			if (!may_contain(item, childRelative))
				continue;
			status_t error = walk(base, childRelative, item, _files, _bytes);
			if (error != B_OK)
				return error;
			continue;
		}
		// links are not settings; other kinds of nodes are not files
		if (!S_ISREG(st.st_mode))
			continue;
		if (item != NULL && !item->Matches(childRelative.String()))
			continue;
		if (childRelative.EndsWith(".settings-sync-new"))
			continue;
		FileInfo info;
		info.relative = childRelative;
		info.absolute = childAbsolute;
		info.st = st;
		_files[childRelative.String()] = info;
		_bytes += st.st_size;
		if ((int32)_files.size() > kMaxFiles || _bytes > kMaxBytes)
			return B_FILE_TOO_LARGE;
	}
	return B_OK;
}


static status_t
collect_item_files(const SyncItemDefinition& item,
	std::map<std::string, FileInfo>& _files)
{
	_files.clear();
	BPath basePath = item.BasePath();
	BString base(basePath.Path());
	off_t bytes = 0;
	BStringList walked;
	for (int32 i = 0; i < item.include.CountStrings(); i++) {
		BString prefix = literal_prefix(item.include.StringAt(i));
		// one walk for a folder that several patterns start in
		bool done = false;
		for (int32 j = 0; j < walked.CountStrings() && !done; j++) {
			const BString& other = walked.StringAt(j);
			done = other.IsEmpty() || prefix == other
				|| prefix.StartsWith(BString(other) << "/");
		}
		if (done)
			continue;
		walked.Add(prefix);
		status_t error = walk(base, prefix, &item, _files, bytes);
		if (error != B_OK)
			return error;
	}
	return B_OK;
}


static status_t
read_file(const char* path, BString& _data)
{
	BFile file(path, B_READ_ONLY);
	status_t error = file.InitCheck();
	if (error != B_OK)
		return error;
	off_t size;
	if ((error = file.GetSize(&size)) != B_OK)
		return error;
	char* buffer = _data.LockBuffer(size + 1);
	if (buffer == NULL)
		return B_NO_MEMORY;
	ssize_t bytesRead = file.Read(buffer, size);
	_data.UnlockBuffer(bytesRead > 0 ? bytesRead : 0);
	if (bytesRead < 0)
		return bytesRead;
	return bytesRead == size ? B_OK : B_BUSY;
}


/*!	Tracker's notes on where icons sit are not settings. */
static bool
is_synced_attribute(const char* name)
{
	return strncmp(name, "_trk/", 5) != 0;
}


static status_t
add_file(BMessage& bundle, const char* relative, const char* absolute,
	const struct stat& st, const SyncItemDefinition* item)
{
	BString data;
	status_t error = read_file(absolute, data);
	if (error != B_OK)
		return error;
	BStringList keys;
	if (item != NULL && item->IsKeptLocal(relative, &keys))
		data = json_without(data, keys);

	BMessage file;
	file.AddString("path", relative);
	file.AddData("data", B_RAW_TYPE, data.String(), data.Length());
	file.AddInt32("mode", st.st_mode & 0777);

	BNode node(absolute);
	if (node.InitCheck() == B_OK) {
		BStringList names;
		char name[B_ATTR_NAME_LENGTH];
		while (node.GetNextAttrName(name) == B_OK) {
			if (is_synced_attribute(name))
				names.Add(name);
		}
		names.Sort();
		for (int32 i = 0; i < names.CountStrings(); i++) {
			attr_info info;
			if (node.GetAttrInfo(names.StringAt(i), &info) != B_OK
				|| info.size > 1024 * 1024) {
				continue;
			}
			std::vector<char> buffer(info.size);
			ssize_t bytesRead = node.ReadAttr(names.StringAt(i), info.type, 0,
				buffer.data(), info.size);
			if (bytesRead < 0)
				continue;
			BMessage attribute;
			attribute.AddString("name", names.StringAt(i));
			attribute.AddUInt32("type", info.type);
			attribute.AddData("data", B_RAW_TYPE, buffer.data(), bytesRead);
			file.AddMessage("attr", &attribute);
		}
	}
	return bundle.AddMessage("file", &file);
}


// #pragma mark - keys


static BString
keyring_argument(const BMessage& spec)
{
	return spec.GetString("keyring", "");
}


static const char*
keyring_name(const BString& keyring)
{
	// the master keyring has no name of its own
	return keyring.IsEmpty() ? NULL : keyring.String();
}


static void
add_key_message(BMessage& _keys, const BString& keyring, const BKey& key)
{
	BMessage message;
	message.AddString("keyring", keyring);
	message.AddUInt32("type", key.Type());
	message.AddUInt32("purpose", key.Purpose());
	message.AddString("identifier", key.Identifier());
	message.AddString("secondary", key.SecondaryIdentifier());
	message.AddData("data", B_RAW_TYPE, key.Data(), key.DataLength());
	_keys.AddMessage("key", &message);
}


/*!	The item's keys of the key store, as "key" messages. The key store asks
	the user once whether the server may read the keyring.
*/
static status_t
collect_keys(const SyncItemDefinition& item, BMessage& _keys)
{
	_keys.MakeEmpty();
	BKeyStore store;
	BMessage spec;
	for (int32 i = 0; item.keys.FindMessage("key", i, &spec) == B_OK; i++) {
		BString keyring = keyring_argument(spec);
		const char* identifier = spec.GetString("identifier", "*");
		const char* secondary = spec.GetString("secondary", "*");
		static const BKeyType kTypes[] = {
			B_KEY_TYPE_PASSWORD, B_KEY_TYPE_GENERIC
		};
		for (size_t t = 0; t < 2; t++) {
			uint32 cookie = 0;
			while (true) {
				BPasswordKey password;
				BKey generic;
				BKey& key = kTypes[t] == B_KEY_TYPE_PASSWORD
					? (BKey&)password : generic;
				status_t error = store.GetNextKey(keyring_name(keyring),
					kTypes[t], B_KEY_PURPOSE_ANY, cookie, key);
				if (error == B_ENTRY_NOT_FOUND || error == B_BAD_VALUE)
					break;
				if (error != B_OK) {
					// a keyring that does not exist has no keys
					if (error == B_NAME_NOT_FOUND)
						break;
					return error;
				}
				if (fnmatch(identifier, key.Identifier(), 0) == 0
					&& fnmatch(secondary, key.SecondaryIdentifier(), 0) == 0) {
					add_key_message(_keys, keyring, key);
				}
			}
		}
	}
	return B_OK;
}


static bool
key_matches_spec(const BMessage& key, const BMessage& spec)
{
	return BString(key.GetString("keyring", "")) == keyring_argument(spec)
		&& fnmatch(spec.GetString("identifier", "*"),
			key.GetString("identifier", ""), 0) == 0
		&& fnmatch(spec.GetString("secondary", "*"),
			key.GetString("secondary", ""), 0) == 0;
}


static status_t
make_key(const BMessage& message, BKey*& _key)
{
	const void* data;
	ssize_t size;
	if (message.FindData("data", B_RAW_TYPE, &data, &size) != B_OK)
		return B_BAD_DATA;
	uint32 type = message.GetUInt32("type", B_KEY_TYPE_GENERIC);
	if (type == B_KEY_TYPE_PASSWORD)
		_key = new BPasswordKey;
	else if (type == B_KEY_TYPE_GENERIC)
		_key = new BKey;
	else
		return B_NOT_SUPPORTED;
	_key->SetPurpose((BKeyPurpose)message.GetUInt32("purpose",
		B_KEY_PURPOSE_GENERIC));
	_key->SetIdentifier(message.GetString("identifier", ""));
	_key->SetSecondaryIdentifier(message.GetString("secondary", ""));
	_key->SetData((const uint8*)data, size);
	return B_OK;
}


/*!	Makes the item's keys those of \a keys: the ones it does not have go,
	the others are added or replaced.
*/
static status_t
apply_keys(const SyncItemDefinition& item, const BMessage& keys)
{
	BMessage current;
	status_t error = collect_keys(item, current);
	if (error != B_OK)
		return error;

	BKeyStore store;
	BMessage key;
	for (int32 i = 0; current.FindMessage("key", i, &key) == B_OK; i++) {
		BKey* old;
		if (make_key(key, old) != B_OK)
			continue;
		BString keyring = key.GetString("keyring", "");
		store.RemoveKey(keyring_name(keyring), *old);
		delete old;
	}

	BStringList keyrings;
	for (int32 i = 0; keys.FindMessage("key", i, &key) == B_OK; i++) {
		bool wanted = false;
		BMessage spec;
		for (int32 j = 0; item.keys.FindMessage("key", j, &spec) == B_OK
				&& !wanted; j++) {
			wanted = key_matches_spec(key, spec);
		}
		// a bundle only brings the keys its definition is about
		if (!wanted)
			continue;
		BString keyring = key.GetString("keyring", "");
		if (!keyring.IsEmpty() && !keyrings.HasString(keyring)) {
			store.AddKeyring(keyring.String());
			keyrings.Add(keyring);
		}
		BKey* newKey;
		if (make_key(key, newKey) != B_OK)
			continue;
		status_t addError = store.AddKey(keyring_name(keyring), *newKey);
		delete newKey;
		if (addError != B_OK && error == B_OK)
			error = addError;
	}
	return error;
}


// #pragma mark - hashes


static void
md5_string(MD5_CTX& context, const char* string)
{
	MD5_Update(&context, string, strlen(string) + 1);
}


static void
md5_data(MD5_CTX& context, const BMessage& message, const char* field)
{
	const void* data;
	ssize_t size = 0;
	if (message.FindData(field, B_RAW_TYPE, &data, &size) != B_OK)
		size = 0;
	uint64 length = size;
	MD5_Update(&context, &length, sizeof(length));
	if (size > 0)
		MD5_Update(&context, data, size);
}


static BString
md5_result(MD5_CTX& context)
{
	unsigned char digest[16];
	MD5_Final(digest, &context);
	BString hex;
	for (int i = 0; i < 16; i++) {
		char byte[3];
		snprintf(byte, sizeof(byte), "%02x", digest[i]);
		hex << byte;
	}
	return hex;
}


BString
BundleHash(const BMessage& bundle)
{
	// in the order of the paths, whatever order they were added in
	std::map<std::string, int32> order;
	BMessage file;
	for (int32 i = 0; bundle.FindMessage("file", i, &file) == B_OK; i++)
		order[file.GetString("path", "")] = i;

	MD5_CTX context;
	MD5_Init(&context);
	for (std::map<std::string, int32>::iterator it = order.begin();
			it != order.end(); it++) {
		bundle.FindMessage("file", it->second, &file);
		md5_string(context, it->first.c_str());
		int32 mode = file.GetInt32("mode", 0);
		MD5_Update(&context, &mode, sizeof(mode));
		if (is_json_path(it->first.c_str())) {
			// The files keep their bytes; the hash leaves out the white
			// space, so the same settings saved by two programs (or
			// pretty-printed or not) are the same.
			const void* data;
			ssize_t size = 0;
			BString text;
			if (file.FindData("data", B_RAW_TYPE, &data, &size) == B_OK
				&& size > 0) {
				char* buffer = text.LockBuffer(size);
				if (buffer != NULL) {
					memcpy(buffer, data, size);
					text.UnlockBuffer(size);
				}
			}
			BString minified = json_minified(text);
			uint64 length = minified.Length();
			MD5_Update(&context, &length, sizeof(length));
			if (length > 0)
				MD5_Update(&context, minified.String(), length);
		} else
			md5_data(context, file, "data");
		BMessage attribute;
		for (int32 j = 0; file.FindMessage("attr", j, &attribute) == B_OK;
				j++) {
			md5_string(context, attribute.GetString("name", ""));
			uint32 type = attribute.GetUInt32("type", 0);
			MD5_Update(&context, &type, sizeof(type));
			md5_data(context, attribute, "data");
		}
	}

	std::map<std::string, int32> keyOrder;
	BMessage key;
	for (int32 i = 0; bundle.FindMessage("key", i, &key) == B_OK; i++) {
		BString name;
		name << key.GetString("keyring", "") << '\1'
			<< key.GetString("identifier", "") << '\1'
			<< key.GetString("secondary", "") << '\1'
			<< key.GetUInt32("type", 0);
		keyOrder[name.String()] = i;
	}
	for (std::map<std::string, int32>::iterator it = keyOrder.begin();
			it != keyOrder.end(); it++) {
		bundle.FindMessage("key", it->second, &key);
		md5_string(context, it->first.c_str());
		uint32 purpose = key.GetUInt32("purpose", 0);
		MD5_Update(&context, &purpose, sizeof(purpose));
		md5_data(context, key, "data");
	}
	return md5_result(context);
}


int32
BundleFileCount(const BMessage& bundle)
{
	int32 count = 0;
	type_code type;
	if (bundle.GetInfo("file", &type, &count) != B_OK)
		count = 0;
	return count;
}



bool
SyncPresentFileExists(const SyncItemDefinition& item)
{
	BPath base = item.BasePath();
	for (int32 i = 0; i < item.present.CountStrings(); i++) {
		const char* name = item.present.StringAt(i);
		if (strpbrk(name, "*?[") != NULL)
			continue;
		BString path(base.Path());
		path << "/" << name;
		struct stat st;
		if (lstat(path.String(), &st) == 0)
			return true;
	}
	return false;
}

BString
SyncFingerprint(const SyncItemDefinition& item)
{
	std::map<std::string, FileInfo> files;
	if (!item.include.IsEmpty() && collect_item_files(item, files) != B_OK)
		return "busy";

	MD5_CTX context;
	MD5_Init(&context);
	for (std::map<std::string, FileInfo>::iterator it = files.begin();
			it != files.end(); it++) {
		const struct stat& st = it->second.st;
		md5_string(context, it->first.c_str());
		int64 values[] = {
			(int64)st.st_size, (int64)st.st_mtim.tv_sec,
			(int64)st.st_mtim.tv_nsec, (int64)st.st_ctim.tv_sec,
			(int64)st.st_ctim.tv_nsec, (int64)st.st_ino, (int64)st.st_mode
		};
		MD5_Update(&context, values, sizeof(values));
	}
	// The key store asks the user whether the server may read a keyring:
	// not for an application that is not used here.
	bool withKeys = item.keys.HasMessage("key")
		&& (!files.empty() || item.include.IsEmpty());
	if (withKeys) {
		BMessage keys;
		if (collect_keys(item, keys) == B_OK) {
			BMessage bundle;
			BMessage key;
			for (int32 i = 0; keys.FindMessage("key", i, &key) == B_OK; i++)
				bundle.AddMessage("key", &key);
			md5_string(context, BundleHash(bundle).String());
		} else
			md5_string(context, "keys unavailable");
	}
	if (files.empty() && !withKeys) {
		// An exporter keeps its settings elsewhere (a database): its
		// "present" file says it is used here, and is asked once.
		return item.exporter && SyncPresentFileExists(item) ? "present" : "";
	}
	return md5_result(context);
}


time_t
SyncNewestChange(const SyncItemDefinition& item)
{
	std::map<std::string, FileInfo> files;
	time_t newest = 0;
	if (item.include.IsEmpty() || collect_item_files(item, files) != B_OK)
		return 0;
	for (std::map<std::string, FileInfo>::iterator it = files.begin();
			it != files.end(); it++) {
		newest = std::max(newest, (time_t)it->second.st.st_mtime);
	}
	return newest;
}


// #pragma mark - bundles


static status_t
bundle_from_files(const std::map<std::string, FileInfo>& files,
	const SyncItemDefinition* item, BMessage& _bundle, BString& _error)
{
	for (std::map<std::string, FileInfo>::const_iterator it = files.begin();
			it != files.end(); it++) {
		status_t error = add_file(_bundle, it->second.relative,
			it->second.absolute, it->second.st, item);
		if (error == B_ENTRY_NOT_FOUND || error == B_BUSY)
			return B_BUSY;
		if (error != B_OK) {
			_error.SetToFormat("%s: %s", it->second.absolute.String(),
				strerror(error));
			return error;
		}
	}
	return B_OK;
}


status_t
BuildFileBundle(const SyncItemDefinition& item, BMessage& _bundle,
	bool& _present, BString& _error)
{
	_present = false;
	for (int attempt = 0; attempt < 3; attempt++) {
		_bundle.MakeEmpty();
		_bundle.what = kBundleWhat;
		_bundle.AddInt32("format", 1);
		_bundle.AddString("item", item.id);

		BString before = SyncFingerprint(item);
		std::map<std::string, FileInfo> files;
		status_t error = collect_item_files(item, files);
		if (error == B_FILE_TOO_LARGE) {
			_error = "Too many or too large files to sync as settings.";
			return error;
		}
		if (error == B_OK)
			error = bundle_from_files(files, &item, _bundle, _error);
		if (error != B_OK && error != B_BUSY)
			return error;

		BMessage keys;
		if (error == B_OK && item.keys.HasMessage("key")
			&& (!files.empty() || item.include.IsEmpty())) {
			status_t keyError = collect_keys(item, keys);
			if (keyError != B_OK) {
				_error.SetToFormat("The key store did not give its keys: %s",
					strerror(keyError));
				return keyError;
			}
			BMessage key;
			for (int32 i = 0; keys.FindMessage("key", i, &key) == B_OK; i++)
				_bundle.AddMessage("key", &key);
		}

		// files that changed while they were read: try again
		if (error == B_BUSY || SyncFingerprint(item) != before) {
			snooze(200000);
			continue;
		}

		if (item.present.IsEmpty())
			_present = !files.empty() || _bundle.HasMessage("key");
		else {
			BPath base = item.BasePath();
			for (int32 i = 0; i < item.present.CountStrings() && !_present;
					i++) {
				const char* pattern = item.present.StringAt(i);
				for (std::map<std::string, FileInfo>::iterator it
						= files.begin(); it != files.end() && !_present;
						it++) {
					_present = glob_matches(pattern, it->first.c_str());
				}
				if (!_present) {
					// a file the item does not sync can show it too
					BString path(base.Path());
					path << "/" << pattern;
					struct stat st;
					_present = lstat(path.String(), &st) == 0;
				}
			}
		}
		return B_OK;
	}
	_error = "The files kept changing while they were read.";
	return B_BUSY;
}


static status_t
make_parents(const BString& base, const char* relative)
{
	BString path(base);
	path << "/" << relative;
	int32 slash = path.FindLast('/');
	if (slash <= 0)
		return B_OK;
	path.Truncate(slash);
	return create_directory(path.String(), 0700);
}


static status_t
write_file(const BString& absolute, const BMessage& file, const BString& data)
{
	BString temporary(absolute);
	temporary << ".settings-sync-new";
	BFile out(temporary.String(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	status_t error = out.InitCheck();
	if (error != B_OK)
		return error;
	ssize_t written = out.Write(data.String(), data.Length());
	if (written != data.Length()) {
		out.Unset();
		unlink(temporary.String());
		return written < 0 ? written : B_IO_ERROR;
	}
	BMessage attribute;
	for (int32 i = 0; file.FindMessage("attr", i, &attribute) == B_OK; i++) {
		const void* value;
		ssize_t size;
		const char* name = attribute.GetString("name", NULL);
		if (name == NULL || !is_synced_attribute(name)
			|| attribute.FindData("data", B_RAW_TYPE, &value, &size) != B_OK) {
			continue;
		}
		out.WriteAttr(name, attribute.GetUInt32("type", B_RAW_TYPE), 0, value,
			size);
	}
	out.Sync();
	out.Unset();
	chmod(temporary.String(), file.GetInt32("mode", 0600) & 0777);
	if (rename(temporary.String(), absolute.String()) != 0) {
		error = errno;
		unlink(temporary.String());
		return error;
	}
	return B_OK;
}


static BString
file_data(const BMessage& file)
{
	const void* data;
	ssize_t size;
	BString result;
	if (file.FindData("data", B_RAW_TYPE, &data, &size) == B_OK && size > 0) {
		// not SetTo(data, size): that stops at the first NUL, and most
		// files that are not text have one
		char* buffer = result.LockBuffer(size);
		if (buffer != NULL) {
			memcpy(buffer, data, size);
			result.UnlockBuffer(size);
		}
	}
	return result;
}


status_t
ApplyFileBundle(const SyncItemDefinition& item, const BMessage& bundle,
	BString& _error)
{
	BPath basePath = item.BasePath();
	BString base(basePath.Path());

	// everything first: a bundle that is not about this item does nothing
	BMessage file;
	BStringList paths;
	for (int32 i = 0; bundle.FindMessage("file", i, &file) == B_OK; i++) {
		const char* path = file.GetString("path", NULL);
		if (!is_safe_path(path) || !item.Matches(path)) {
			_error.SetToFormat("The settings name a file that is not one of "
				"%s's: %s", item.name.String(), path != NULL ? path : "");
			return B_BAD_DATA;
		}
		paths.Add(path);
	}

	std::map<std::string, FileInfo> current;
	if (!item.include.IsEmpty()) {
		status_t error = collect_item_files(item, current);
		if (error != B_OK) {
			_error = strerror(error);
			return error;
		}
	}

	for (int32 i = 0; bundle.FindMessage("file", i, &file) == B_OK; i++) {
		const char* relative = file.GetString("path", "");
		BString absolute(base);
		absolute << "/" << relative;
		BString data = file_data(file);
		BStringList keys;
		if (item.IsKeptLocal(relative, &keys)) {
			BString local;
			if (read_file(absolute.String(), local) == B_OK)
				data = json_merged(data, json_minified(local), keys);
			else
				data = json_without(data, keys);
		}
		status_t error = make_parents(base, relative);
		if (error == B_OK)
			error = write_file(absolute, file, data);
		if (error != B_OK) {
			_error.SetToFormat("%s: %s", absolute.String(), strerror(error));
			return error;
		}
	}

	for (std::map<std::string, FileInfo>::iterator it = current.begin();
			it != current.end(); it++) {
		if (!paths.HasString(it->first.c_str()))
			unlink(it->second.absolute.String());
	}

	if (item.keys.HasMessage("key")
		&& (bundle.HasMessage("key") || !current.empty())) {
		BMessage keys;
		BMessage key;
		for (int32 i = 0; bundle.FindMessage("key", i, &key) == B_OK; i++)
			keys.AddMessage("key", &key);
		status_t error = apply_keys(item, keys);
		if (error != B_OK) {
			_error.SetToFormat("The key store did not take the keys: %s",
				strerror(error));
			return error;
		}
	}
	return B_OK;
}


status_t
BuildDirectoryBundle(const BPath& directory, BMessage& _bundle,
	BString& _error)
{
	_bundle.MakeEmpty();
	_bundle.what = kBundleWhat;
	_bundle.AddInt32("format", 1);
	std::map<std::string, FileInfo> files;
	off_t bytes = 0;
	status_t error = walk(directory.Path(), "", NULL, files, bytes);
	if (error != B_OK) {
		_error = error == B_FILE_TOO_LARGE
			? "Too many or too large files to sync as settings."
			: strerror(error);
		return error;
	}
	files.erase(kResultName);
	return bundle_from_files(files, NULL, _bundle, _error);
}


void
RemoveTree(const char* path)
{
	struct stat st;
	if (lstat(path, &st) != 0)
		return;
	if (S_ISDIR(st.st_mode)) {
		BStringList names;
		BDirectory directory(path);
		BEntry entry;
		while (directory.GetNextEntry(&entry) == B_OK) {
			char name[B_FILE_NAME_LENGTH];
			if (entry.GetName(name) == B_OK)
				names.Add(name);
		}
		for (int32 i = 0; i < names.CountStrings(); i++) {
			BString child(path);
			child << "/" << names.StringAt(i);
			RemoveTree(child.String());
		}
		rmdir(path);
	} else
		unlink(path);
}


status_t
WriteDirectoryBundle(const BMessage& bundle, const BPath& directory,
	BString& _error)
{
	RemoveTree(directory.Path());
	status_t error = create_directory(directory.Path(), 0700);
	if (error != B_OK) {
		_error = strerror(error);
		return error;
	}
	BString base(directory.Path());
	BMessage file;
	for (int32 i = 0; bundle.FindMessage("file", i, &file) == B_OK; i++) {
		const char* relative = file.GetString("path", NULL);
		if (!is_safe_path(relative) || strcmp(relative, kResultName) == 0)
			continue;
		BString absolute(base);
		absolute << "/" << relative;
		error = make_parents(base, relative);
		if (error == B_OK)
			error = write_file(absolute, file, file_data(file));
		if (error != B_OK) {
			_error.SetToFormat("%s: %s", absolute.String(), strerror(error));
			return error;
		}
	}
	return B_OK;
}


status_t
ReadBundle(const char* path, BMessage& _bundle)
{
	BFile file(path, B_READ_ONLY);
	status_t error = file.InitCheck();
	if (error != B_OK)
		return error;
	error = _bundle.Unflatten(&file);
	if (error != B_OK)
		return error;
	return _bundle.what == kBundleWhat ? B_OK : B_BAD_DATA;
}


status_t
WriteBundle(const char* path, const BMessage& bundle)
{
	BString temporary(path);
	temporary << ".new";
	BFile file(temporary.String(),
		B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	status_t error = file.InitCheck();
	if (error == B_OK)
		error = bundle.Flatten(&file);
	if (error == B_OK)
		error = file.Sync();
	file.Unset();
	chmod(temporary.String(), 0600);
	if (error == B_OK && rename(temporary.String(), path) != 0)
		error = errno;
	if (error != B_OK)
		unlink(temporary.String());
	return error;
}


// #pragma mark - applications that export their own settings


status_t
RunExporter(const SyncItemDefinition& item, bool import,
	const BPath& directory, bigtime_t timeout, BString& _error)
{
	BString result(directory.Path());
	result << "/" << kResultName;
	unlink(result.String());

	const char* argv[] = {
		import ? "--settings-sync-import" : "--settings-sync-export",
		directory.Path(),
		NULL
	};
	team_id team = -1;
	status_t error = be_roster->Launch(item.signature.String(), 2,
		(char**)argv, &team);
	if (error != B_OK && error != B_ALREADY_RUNNING) {
		_error.SetToFormat("%s could not be started: %s", item.name.String(),
			strerror(error));
		return error;
	}

	bigtime_t until = system_time() + timeout;
	while (system_time() < until) {
		BString text;
		if (read_file(result.String(), text) == B_OK) {
			text.Trim();
			if (text == "ok")
				return B_OK;
			_error = text.IsEmpty() ? BString("It failed.") : text;
			return B_ERROR;
		}
		snooze(250000);
	}
	_error.SetToFormat("%s did not finish in time.", item.name.String());
	return B_TIMED_OUT;
}


// #pragma mark - network shares (mount_server)


static const char* const kShareFields[] = {
	"name", "server", "share", "path", "user", "domain", NULL
};
static const char* const kShareFlags[] = {
	"mount at startup", "read only", "encrypt", NULL
};


static BString
share_key(const BMessage& share)
{
	BString key;
	key << share.GetString("server", "") << '\1'
		<< share.GetString("share", "") << '\1'
		<< share.GetString("path", "") << '\1'
		<< share.GetString("user", "");
	return key;
}


static status_t
get_shares(BMessage& _reply)
{
	BMessenger server(kMountServerSignature);
	if (!server.IsValid())
		return B_NAME_NOT_FOUND;
	BMessage request(kGetNetworkShares);
	return server.SendMessage(&request, &_reply, 10000000, 10000000);
}


status_t
BuildHandlerBundle(const SyncItemDefinition& item, BMessage& _bundle,
	bool& _present, BString& _error)
{
	_bundle.MakeEmpty();
	_bundle.what = kBundleWhat;
	_bundle.AddInt32("format", 1);
	_bundle.AddString("item", item.id);
	_present = false;

	BMessage reply;
	status_t error = get_shares(reply);
	if (error != B_OK) {
		_error.SetToFormat("The mount server did not answer: %s",
			strerror(error));
		return error;
	}

	// in a fixed order: the same shares make the same bundle
	std::map<std::string, BMessage> sorted;
	BMessage share;
	BKeyStore store;
	for (int32 i = 0; reply.FindMessage("share", i, &share) == B_OK; i++) {
		BMessage portable;
		for (int f = 0; kShareFields[f] != NULL; f++)
			portable.AddString(kShareFields[f],
				share.GetString(kShareFields[f], ""));
		for (int f = 0; kShareFlags[f] != NULL; f++)
			portable.AddBool(kShareFlags[f],
				share.GetBool(kShareFlags[f], false));
		if (share.GetBool("has password", false)) {
			BString identifier;
			identifier.SetToFormat("smb://%s/%s",
				share.GetString("server", ""), share.GetString("share", ""));
			BPasswordKey key;
			error = store.GetKey(B_KEY_TYPE_PASSWORD, identifier.String(),
				share.GetString("user", ""), false, key);
			if (error == B_OK)
				portable.AddString("password", key.Password());
			else if (error != B_ENTRY_NOT_FOUND) {
				_error.SetToFormat("The key store did not give the password "
					"of %s: %s", identifier.String(), strerror(error));
				return error;
			}
		}
		sorted[share_key(portable).String()] = portable;
	}

	BMessage list('nshs');
	for (std::map<std::string, BMessage>::iterator it = sorted.begin();
			it != sorted.end(); it++) {
		list.AddMessage("share", &it->second);
	}
	_present = !sorted.empty();

	BMallocIO flat;
	list.Flatten(&flat);
	BMessage file;
	file.AddString("path", "network_shares");
	file.AddData("data", B_RAW_TYPE, flat.Buffer(), flat.BufferLength());
	file.AddInt32("mode", 0600);
	_bundle.AddMessage("file", &file);
	return B_OK;
}


status_t
ApplyHandlerBundle(const SyncItemDefinition& item, const BMessage& bundle,
	BString& _error)
{
	BMessage file;
	BMessage list;
	const void* data;
	ssize_t size;
	if (bundle.FindMessage("file", &file) != B_OK
		|| file.FindData("data", B_RAW_TYPE, &data, &size) != B_OK
		|| list.Unflatten((const char*)data) != B_OK) {
		_error = "The network shares are not readable.";
		return B_BAD_DATA;
	}

	BMessage reply;
	status_t error = get_shares(reply);
	if (error != B_OK) {
		_error.SetToFormat("The mount server did not answer: %s",
			strerror(error));
		return error;
	}
	std::map<std::string, int32> existing;
	BMessage share;
	for (int32 i = 0; reply.FindMessage("share", i, &share) == B_OK; i++)
		existing[share_key(share).String()] = share.GetInt32("id", -1);

	BMessenger server(kMountServerSignature);
	BStringList kept;
	for (int32 i = 0; list.FindMessage("share", i, &share) == B_OK; i++) {
		BMessage request(kSetNetworkShare);
		for (int f = 0; kShareFields[f] != NULL; f++)
			request.AddString(kShareFields[f],
				share.GetString(kShareFields[f], ""));
		for (int f = 0; kShareFlags[f] != NULL; f++)
			request.AddBool(kShareFlags[f],
				share.GetBool(kShareFlags[f], false));
		const char* password;
		if (share.FindString("password", &password) == B_OK)
			request.AddString("password", password);
		BString key = share_key(share);
		kept.Add(key);
		std::map<std::string, int32>::iterator found
			= existing.find(key.String());
		if (found != existing.end())
			request.AddInt32("id", found->second);
		else if (share.GetBool("mount at startup", false))
			request.AddBool("mount", true);
		BMessage answer;
		error = server.SendMessage(&request, &answer, 10000000, 60000000);
		if (error == B_OK)
			error = answer.GetInt32("error", B_OK);
		if (error != B_OK && error != B_TIMED_OUT) {
			// a share that does not mount now is still kept
			if (answer.GetInt32("id", -1) < 0) {
				_error.SetToFormat("The share %s could not be added: %s",
					share.GetString("name", ""), strerror(error));
				return error;
			}
		}
	}
	for (std::map<std::string, int32>::iterator it = existing.begin();
			it != existing.end(); it++) {
		if (kept.HasString(it->first.c_str()))
			continue;
		BMessage request(kRemoveNetworkShare);
		request.AddInt32("id", it->second);
		BMessage answer;
		server.SendMessage(&request, &answer, 10000000, 30000000);
	}
	(void)item;
	return B_OK;
}
