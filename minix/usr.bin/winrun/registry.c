/*
 * A user's registry. A handle names a key, never a record in an old copy
 * of the file. Lock a separate, permanent inode before reading the snapshot
 * and keep it locked until the replacement has been renamed into place.
 * Names on disk are UTF-8, string values UTF-16, other values opaque.
 */
#include "winrun.h"
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define HKCU 0x80000001u
#define MORE_DATA 234
#define NO_MORE 259
#define KEY 0xffffffffu
#define LIMIT (16u << 20)

struct record {
	struct record *next;
	char *path, *name;
	u32 type, size;
	void *data;
};
struct key {
	struct key *next;
	char *path;
	u32 access;
};
static struct key *keys;

struct snapshot {
	int atoms;
	int fd;
	char *path;
	struct record *head;
	size_t bytes;
};

static void
discard(struct record *r)
{
	free(r->path);
	free(r->name);
	free(r->data);
	free(r);
}

static void
finish(struct snapshot *s)
{
	while (s->head) {
		struct record *r = s->head;
		s->head = r->next;
		discard(r);
	}
	if (s->fd >= 0)
		close(s->fd);
	free(s->path);
}

/* Keep the in-process lock as well: POSIX record locks are per process. */
#define TRANSACTION(s) LOCKED; struct snapshot s __attribute__((cleanup(finish))) = { .fd = -1 }

static u32
read_registry(struct snapshot *s)
{
	const char *home = getenv("HOME");
	struct record **tail = &s->head;
	struct flock fl = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
	char *lockpath;
	FILE *f;
	u32 header[4] = { 0 }, magic;
	size_t n;

	if (!home || !*home) {
		struct passwd *pw = getpwuid(getuid());
		if (!pw)
			return ERROR_FILE_NOT_FOUND;
		home = pw->pw_dir;
	}
	if (asprintf(&s->path, "%s/.winrun-%s", home, s->atoms ? "atoms" : "registry") < 0 ||
	    asprintf(&lockpath, "%s.lock", s->path) < 0)
		die("out of memory");
	s->fd = open(lockpath, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
	free(lockpath);
	if (s->fd < 0)
		return win_error(errno);
	while (fcntl(s->fd, F_SETLKW, &fl) < 0)
		if (errno != EINTR)
			return win_error(errno);
	if (!(f = fopen(s->path, "rb")))
		return errno == ENOENT ? 0 : win_error(errno);
	if (fread(&magic, sizeof(magic), 1, f) != 1 || magic != 0x31524757)
		goto bad;
	while ((n = fread(header, 1, sizeof(header), f)) != 0) {
		struct record *r;
		u32 a = header[0], b = header[1], len = header[3];

		if (n != sizeof(header) || !a || !b || a > 65536 || b > 65536 ||
		    len > LIMIT || (s->bytes += sizeof(header) + a + b + len) > LIMIT)
			goto bad;
		if (!(r = calloc(1, sizeof(*r))) || !(r->path = malloc(a)) ||
		    !(r->name = malloc(b)) || !(r->data = malloc(len + 4)))
			die("out of memory");
		*tail = r;
		tail = &r->next;
		r->type = header[2];
		r->size = len;
		if (fread(r->path, 1, a, f) != a || fread(r->name, 1, b, f) != b ||
		    fread(r->data, 1, len, f) != len || r->path[a-1] || r->name[b-1])
			goto bad;
		memset((u8 *)r->data + len, 0, 4);
	}
	if (!ferror(f)) {
		fclose(f);
		return 0;
	}
bad:
	fclose(f);
	return 13;	/* ERROR_INVALID_DATA: never overwrite a damaged file */
}

static u32
save(struct snapshot *s)
{
	struct record *r;
	char *tmp;
	FILE *f;
	int fd, ok;
	u32 magic = 0x31524757;
	size_t bytes = 0;

	if (asprintf(&tmp, "%s.XXXXXX", s->path) < 0)
		die("out of memory");
	fd = mkstemp(tmp);
	if (fd < 0 || !(f = fdopen(fd, "wb"))) {
		if (fd >= 0) {
			close(fd);
			unlink(tmp);
		}
		free(tmp);
		return ERROR_ACCESS_DENIED;
	}
	ok = fwrite(&magic, sizeof(magic), 1, f) == 1;
	for (r = s->head; ok && r; r = r->next) {
		u32 h[] = { strlen(r->path)+1, strlen(r->name)+1, r->type, r->size };
		bytes += sizeof(h) + h[0] + h[1] + h[3];
		ok = bytes <= LIMIT && h[0] <= 65536 && h[1] <= 65536 &&
		    fwrite(h, sizeof(h), 1, f) == 1 &&
		    fwrite(r->path, 1, h[0], f) == h[0] &&
		    fwrite(r->name, 1, h[1], f) == h[1] &&
		    (!h[3] || fwrite(r->data, 1, h[3], f) == h[3]);
	}
	ok = ok && !fflush(f) && !fsync(fd);
	if (fclose(f) || !ok || rename(tmp, s->path)) {
		unlink(tmp);
		free(tmp);
		return 1016;	/* ERROR_REGISTRY_IO_FAILED */
	}
	free(tmp);
	return 0;
}

static struct record *
lookup(struct snapshot *s, const char *path, const char *name, int create)
{
	struct record **p, *r;

	for (p = &s->head; (r = *p); p = &r->next)
		if ((r->type == KEY) == !name && !strcasecmp(r->path, path) &&
		    (!name || !strcasecmp(name, r->name)))
			return r;
	if (!create)
		return NULL;
	if (!(r = calloc(1, sizeof(*r))) || !(r->path = strdup(path)) ||
	    !(r->name = strdup(name ? name : "")))
		die("out of memory");
	r->type = name ? 0 : KEY;
	return *p = r;
}

static u32
resolve(HANDLE h, u32 access, const char **path)
{
	struct key *k;

	if ((u32)(u64)h == HKCU) {
		*path = "";
		return 0;
	}
	if (((u32)(u64)h & ~7u) == 0x80000000)
		return access & 6 ? ERROR_ACCESS_DENIED : ERROR_FILE_NOT_FOUND;
	for (k = keys; k; k = k->next)
		if (k == h) {
			*path = k->path;
			return (k->access & access) == access ? 0 : ERROR_ACCESS_DENIED;
		}
	return ERROR_INVALID_HANDLE;
}

static char *
join(const char *base, const char *sub)
{
	char *path;
	size_t n;

	if (!sub)
		sub = "";
	if (asprintf(&path, "%s%s%s", base, *base && *sub ? "\\" : "", sub) < 0)
		die("out of memory");
	for (n = strlen(path); n && path[n-1] == '\\'; n--)
		path[n-1] = 0;
	return path;
}

static u32
open_key(HANDLE h, const char *sub, u32 access, HANDLE *out, int create, u32 *disp)
{
	struct key *k;
	const char *base;
	char *path, *p;
	u32 e;
	int exists;
	TRANSACTION(s);

	if (!out)
		return ERROR_INVALID_PARAMETER;
	*out = NULL;
	if ((e = resolve(h, create ? 4 : 0, &base)) || (e = read_registry(&s)))
		return e;
	path = join(base, sub);
	exists = !*path || lookup(&s, path, NULL, 0) != NULL;
	if (!exists && !create) {
		free(path);
		return ERROR_FILE_NOT_FOUND;
	}
	if (!exists) {
		for (p = path; *p; p++)
			if (*p == '\\') {
				*p = 0;
				lookup(&s, path, NULL, 1);
				*p = '\\';
			}
		lookup(&s, path, NULL, 1);
		if ((e = save(&s))) {
			free(path);
			return e;
		}
	}
	if (!(k = malloc(sizeof(*k))))
		die("out of memory");
	*k = (struct key){ keys, path, access };
	*out = keys = k;
	if (disp)
		*disp = exists ? 2 : 1;
	return 0;
}

static W u32
RegCloseKey(HANDLE h)
{
	struct key **p, *k;
	LOCKED;

	if (((u32)(u64)h & ~7u) == 0x80000000)
		return 0;
	for (p = &keys; (k = *p); p = &k->next)
		if (h == k) {
			*p = k->next;
			free(k->path);
			free(k);
			return 0;
		}
	return ERROR_INVALID_HANDLE;
}

static int
string_type(u32 type)
{
	return type == 1 || type == 2 || type == 7;
}

static u32
set_value(HANDLE h, const char *name, u32 type, const void *data, u32 n, int ansi)
{
	const char *path;
	struct record *r;
	u32 e;
	TRANSACTION(s);

	if ((n && !data) || n > LIMIT || type == KEY)
		return ERROR_INVALID_PARAMETER;
	if ((e = resolve(h, 2, &path)) || (e = read_registry(&s)))
		return e;
	if (*path && !lookup(&s, path, NULL, 0))
		return 1018;	/* ERROR_KEY_DELETED */
	r = lookup(&s, path, name ? name : "", 1);
	free(r->data);
	r->type = type;
	r->size = ansi && string_type(type) ? 2 * to16(data, n, NULL, 0) : n;
	if (!(r->data = calloc(1, r->size + 4)))
		die("out of memory");
	if (ansi && string_type(type))
		to16(data, n, r->data, r->size / 2);
	else if (n)
		memcpy(r->data, data, n);
	return save(&s);
}

static u32
copy_value(struct record *r, u32 *type, void *out, u32 *size, int ansi, int terminate)
{
	u32 n = r->size, room = out && size ? *size : 0;
	int string = string_type(r->type);

	if (out && !size)
		return ERROR_INVALID_PARAMETER;
	if (type)
		*type = r->type;
	if (!size)
		return 0;
	if (terminate && string) {
		n += n & 1;
		if (!n || FIELD(wc, r->data, n - 2))
			n += 2;
	}
	if (ansi && string)
		n = to8(r->data, n / 2, NULL, 0);
	*size = n;
	if (!out)
		return 0;
	if (n > room)
		return MORE_DATA;
	if (ansi && string)
		to8(r->data, r->size / 2, out, room);
	else
		memcpy(out, r->data, n);
	if (ansi && string && terminate && n)
		((char *)out)[n - 1] = 0;
	return 0;
}

static u32
query(HANDLE h, const char *sub, const char *name, u32 *type, void *out,
    u32 *size, int ansi, int get, u32 flags)
{
	const char *base;
	char *path;
	u32 e, room = out && size ? *size : 0, mask = flags & 0xffff;
	struct record *r;
	TRANSACTION(s);

	if ((e = resolve(h, 1, &base)) || (e = read_registry(&s)))
		goto done;
	path = join(base, sub);
	r = lookup(&s, path, name ? name : "", 0);
	free(path);
	if (!r)
		e = ERROR_FILE_NOT_FOUND;
	else if (mask && mask != 0xffff && !(mask & (r->type == 7 ? 32 :
	    r->type == 11 ? 64 : r->type <= 4 ? 1u << r->type : 0)))
		e = 1630;	/* ERROR_UNSUPPORTED_TYPE */
	else if (get && r->type == 2 && !(flags & 0x10000000))
		e = ERROR_NOT_SUPPORTED;
	else
		e = copy_value(r, type, out, size, ansi, get);
done:
	if (e && out && (flags & 0x20000000))
		memset(out, 0, room);
	return e;
}

/* Return the part below base, without a leading separator. */
static const char *
below(const char *path, const char *base)
{
	size_t n = strlen(base);

	if (!n)
		return path;
	if (strncasecmp(path, base, n) || path[n] != '\\')
		return NULL;
	return path + n + 1;
}

static u32
enumerate(HANDLE h, u32 index, void *name, u32 *room, u32 *type,
    void *data, u32 *size, int keys_only, int ansi)
{
	const char *path, *text;
	struct record *r;
	u32 e, n;
	TRANSACTION(s);

	if (!room || !name)
		return ERROR_INVALID_PARAMETER;
	if ((e = resolve(h, keys_only ? 8 : 1, &path)) || (e = read_registry(&s)))
		return e;
	for (r = s.head; r; r = r->next) {
		if (keys_only) {
			if (r->type != KEY || !(text = below(r->path, path)) ||
			    strchr(text, '\\'))
				continue;
		} else {
			if (r->type == KEY || strcasecmp(r->path, path))
				continue;
			text = r->name;
		}
		if (index--)
			continue;
		n = ansi ? strlen(text) : to16(text, strlen(text), NULL, 0);
		if (*room <= n)
			return MORE_DATA;
		if (ansi)
			memcpy(name, text, n + 1);
		else
			to16(text, strlen(text) + 1, name, *room);
		*room = n;
		return keys_only ? 0 : copy_value(r, type, data, size, ansi, 0);
	}
	return NO_MORE;
}

static W u32
RegEnumKeyExW(HANDLE h, u32 i, wc *name, u32 *n, void *reserved,
    wc *class, u32 *len, u64 *time)
{
	u32 e = enumerate(h, i, name, n, NULL, NULL, NULL, 1, 0);
	if (!e) {
		if (class && len && *len)
			*class = 0;
		if (len)
			*len = 0;
		if (time)
			*time = 0;
	}
	return e;
}

static u32
erase(HANDLE h, const char *sub, const char *name, int tree)
{
	const char *base;
	char *path;
	struct record **p, *r;
	u32 e;
	int changed = 0;
	TRANSACTION(s);

	if ((e = resolve(h, name ? 2 : 0, &base)) || (e = read_registry(&s)))
		return e;
	path = join(base, sub);
	if (!name && !tree) {
		if (!sub || !*sub) {
			free(path);
			return ERROR_INVALID_PARAMETER;
		}
		for (r = s.head; r; r = r->next)
			if (r->type == KEY && below(r->path, path)) {
				free(path);
				return ERROR_ACCESS_DENIED;
			}
	}
	for (p = &s.head; (r = *p);) {
		int match = !strcasecmp(r->path, path);

		if (name)
			match = match && r->type != KEY && !strcasecmp(name, r->name);
		else if (tree)
			match = (match && (sub || r->type != KEY)) || below(r->path, path);
		if (match) {
			*p = r->next;
			discard(r);
			changed = 1;
		} else
			p = &r->next;
	}
	free(path);
	return changed ? save(&s) : tree && !sub ? 0 : ERROR_FILE_NOT_FOUND;
}

static W u32
RegDeleteTreeW(HANDLE h, const wc *sub)
{
	char *s = dup8(sub);
	u32 e = erase(h, s, NULL, 1);
	free(s);
	return e;
}

static W u32
RegCreateKeyExA(HANDLE h, const char *sub, u32 reserved, char *class,
    u32 options, u32 access, void *security, HANDLE *out, u32 *disp)
{
	if (reserved || options || security || (class && *class))
		return ERROR_NOT_SUPPORTED;
	return open_key(h, sub, access, out, 1, disp);
}

static W u32
RegCreateKeyExW(HANDLE h, const wc *sub, u32 reserved, wc *class,
    u32 options, u32 access, void *security, HANDLE *out, u32 *disp)
{
	char *s = dup8(sub), *c = dup8(class);
	u32 e = RegCreateKeyExA(h, s, reserved, c, options, access, security, out, disp);
	free(s);
	free(c);
	return e;
}

static W u32
RegOpenKeyExA(HANDLE h, const char *sub, u32 options, u32 access, HANDLE *out)
{
	return open_key(h, sub, access, out, 0, NULL);
}

static W u32
RegOpenKeyExW(HANDLE h, const wc *sub, u32 options, u32 access, HANDLE *out)
{
	char *s = dup8(sub);
	u32 e = RegOpenKeyExA(h, s, options, access, out);
	free(s);
	return e;
}

static W u32
RegSetValueExA(HANDLE h, const char *name, u32 reserved, u32 type, const void *data, u32 n)
{
	return set_value(h, name, type, data, n, 1);
}

static W u32
RegSetValueExW(HANDLE h, const wc *name, u32 reserved, u32 type, const void *data, u32 n)
{
	char *s = dup8(name);
	u32 e = set_value(h, s, type, data, n, 0);
	free(s);
	return e;
}

static W u32
RegQueryValueExA(HANDLE h, const char *name, void *reserved, u32 *type, void *data, u32 *n)
{
	return query(h, NULL, name, type, data, n, 1, 0, 0);
}

static W u32
RegQueryValueExW(HANDLE h, const wc *name, void *reserved, u32 *type, void *data, u32 *n)
{
	char *s = dup8(name);
	u32 e = query(h, NULL, s, type, data, n, 0, 0, 0);
	free(s);
	return e;
}

static W u32
RegGetValueA(HANDLE h, const char *sub, const char *name, u32 flags, u32 *type,
    void *data, u32 *n)
{
	return query(h, sub, name, type, data, n, 1, 1, flags);
}

static W u32
RegGetValueW(HANDLE h, const wc *sub, const wc *name, u32 flags, u32 *type,
    void *data, u32 *n)
{
	char *s = dup8(sub), *v = dup8(name);
	u32 e = query(h, s, v, type, data, n, 0, 1, flags);
	free(s);
	free(v);
	return e;
}

static W u32
RegEnumValueA(HANDLE h, u32 i, char *name, u32 *room, void *reserved,
    u32 *type, void *data, u32 *size)
{
	return enumerate(h, i, name, room, type, data, size, 0, 1);
}

static W u32
RegEnumValueW(HANDLE h, u32 i, wc *name, u32 *room, void *reserved,
    u32 *type, void *data, u32 *size)
{
	return enumerate(h, i, name, room, type, data, size, 0, 0);
}

static W u32 RegDeleteKeyA(HANDLE h, const char *sub)
{ return erase(h, sub, NULL, 0); }
static W u32 RegDeleteValueA(HANDLE h, const char *name)
{ return erase(h, NULL, name ? name : "", 0); }

static W u32
RegDeleteKeyW(HANDLE h, const wc *sub)
{
	char *s = dup8(sub);
	u32 e = RegDeleteKeyA(h, s);
	free(s);
	return e;
}

static W u32
RegDeleteValueW(HANDLE h, const wc *name)
{
	char *s = dup8(name);
	u32 e = RegDeleteValueA(h, s);
	free(s);
	return e;
}

const struct export registry_exports[] = {
	F(RegCreateKeyExA), F(RegCreateKeyExW), F(RegOpenKeyExA), F(RegOpenKeyExW),
	F(RegCloseKey), F(RegSetValueExA), F(RegSetValueExW),
	F(RegQueryValueExA), F(RegQueryValueExW), F(RegGetValueA), F(RegGetValueW),
	F(RegEnumKeyExW), F(RegEnumValueW), F(RegEnumValueA), F(RegDeleteKeyA),
	F(RegDeleteKeyW), F(RegDeleteValueA), F(RegDeleteValueW), F(RegDeleteTreeW),
	END
};

/* Global string atoms share the transaction mechanism, but use a separate
 * namespace from HKCU. Store a reference count and the assigned atom. */
static u16
atom_op(const wc *name, u16 remove)
{
	u32 error, id = 0, refs;
	struct record *r, **p;
	u8 used[0x4000 / 8] = { 0 };
	char *str;
	TRANSACTION(s);

	if (!remove && (u64)name < 0x10000)
		return (u64)name < 0xc000 ? (u64)name : fail(ERROR_INVALID_PARAMETER);
	if (!remove && (!*name || len16(name) > 255))
		return fail(ERROR_INVALID_PARAMETER);
	s.atoms = 1;
	if ((error = read_registry(&s)))
		return fail(error);
	str = dup8(name);
	for (p = &s.head; (r = *p); p = &r->next) {
		id = r->type;
		if (r->size != 4 || id < 0xc000 || id > 0xffff) {
			free(str);
			return fail(1015);
		}
		used[(id - 0xc000) / 8] |= 1 << (id % 8);
		if (remove ? id == remove : !strcasecmp(r->name, str))
			break;
	}
	if (r) {
		refs = *(u32 *)r->data;
		if (remove && refs <= 1) {
			*p = r->next;
			discard(r);
		} else
			*(u32 *)r->data = remove ? refs - 1 : refs + 1;
	} else {
		for (id = 0xc000; id <= 0xffff; id++)
			if (!(used[(id - 0xc000) / 8] & (1 << (id % 8))))
				break;
		if (remove || id > 0xffff) {
			free(str);
			return fail(remove ? ERROR_INVALID_HANDLE : ERROR_NOT_ENOUGH_MEMORY);
		}
		r = lookup(&s, "", str, 1);
		r->type = id;
		r->size = 4;
		if (!(r->data = malloc(4)))
			die("out of memory");
		*(u32 *)r->data = 1;
	}
	free(str);
	if ((error = save(&s)))
		return fail(error);
	return id;
}

static W u16 GlobalAddAtomW(const wc *s) { return atom_op(s, 0); }
static W u16 GlobalDeleteAtom(u16 id)
{ return id < 0xc000 || atom_op(NULL, id) ? 0 : id; }

const struct export atom_exports[] = {
	F(GlobalAddAtomW), F(GlobalDeleteAtom), END
};
