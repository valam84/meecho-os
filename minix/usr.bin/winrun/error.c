/* errno, Windows' last error, and the C run-time's own errno numbers. */
#include "winrun.h"
#include <sys/stat.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>

static const struct { int unix_no; u16 win, crt; } errors[] = {
	{ ENOENT, ERROR_FILE_NOT_FOUND, 2 },	{ ENOTDIR, 3, 20 },
	{ EMFILE, 4, 24 },			{ ENFILE, 4, 23 },
	{ EACCES, ERROR_ACCESS_DENIED, 13 },	{ EPERM, ERROR_ACCESS_DENIED, 1 },
	{ EISDIR, ERROR_ACCESS_DENIED, 21 },	{ EROFS, 19, 30 },
	{ EBADF, ERROR_INVALID_HANDLE, 9 },	{ ENOMEM, ERROR_NOT_ENOUGH_MEMORY, 12 },
	{ EXDEV, 17, 18 },			{ EBUSY, 32, 16 },
	{ ETXTBSY, 32, 16 },			{ EEXIST, ERROR_ALREADY_EXISTS, 17 },
	{ EINVAL, ERROR_INVALID_PARAMETER, 22 },
	{ EPIPE, ERROR_BROKEN_PIPE, 32 },	{ ENOSPC, 112, 28 },
	{ ENAMETOOLONG, 206, 38 },		{ ENOTEMPTY, 145, 41 },
	{ ESPIPE, 131, 29 },			{ EIO, 1117, 5 },
	{ EFBIG, 223, 27 },			{ ENOEXEC, 193, 8 },
	{ EINTR, 995, 4 },			{ EAGAIN, 232, 11 },
	{ ENOSYS, 120, 40 },			{ ECHILD, 128, 10 },
	{ ELOOP, 1921, 114 },			{ EILSEQ, 1113, 42 },
	{ EDOM, ERROR_INVALID_PARAMETER, 33 },	{ ERANGE, 534, 34 },
	{ ENOTTY, 1, 25 },			{ EFAULT, 998, 14 },
	{ EOPNOTSUPP, ERROR_NOT_SUPPORTED, 129 },
};

static const struct { u32 win; const char *text; } texts[] = {
	{ 0, "The operation completed successfully." },
	{ 1, "Incorrect function." },
	{ 2, "The system cannot find the file specified." },
	{ 3, "The system cannot find the path specified." },
	{ 4, "The system cannot open the file." },
	{ 5, "Access is denied." },
	{ 6, "The handle is invalid." },
	{ 8, "Not enough memory resources are available to process this command." },
	{ 17, "The system cannot move the file to a different disk drive." },
	{ 18, "There are no more files." },
	{ 19, "The media is write protected." },
	{ 32, "The process cannot access the file because it is being used by another process." },
	{ 50, "The request is not supported." },
	{ 80, "The file exists." },
	{ 87, "The parameter is incorrect." },
	{ 109, "The pipe has been ended." },
	{ 112, "There is not enough space on the disk." },
	{ 120, "This function is not supported on this system." },
	{ 122, "The data area passed to a system call is too small." },
	{ 123, "The filename, directory name, or volume label syntax is incorrect." },
	{ 126, "The specified module could not be found." },
	{ 127, "The specified procedure could not be found." },
	{ 145, "The directory is not empty." },
	{ 183, "Cannot create a file when that file already exists." },
	{ 193, "%1 is not a valid Win32 application." },
	{ 203, "The system could not find the environment option that was entered." },
	{ 206, "The filename or extension is too long." },
};

__thread int crt_errno;

u32
win_error(int e)
{
	size_t i;

	for (i = 0; i < NELEM(errors); i++)
		if (errors[i].unix_no == e)
			return errors[i].win;
	return 31;			/* ERROR_GEN_FAILURE */
}

int
crt_errno_of(int e)
{
	size_t i;

	for (i = 0; i < NELEM(errors); i++)
		if (errors[i].unix_no == e)
			return errors[i].crt;
	return 22;
}

const char *
error_text(u32 e)
{
	size_t i;

	for (i = 0; i < NELEM(texts); i++)
		if (texts[i].win == e)
			return texts[i].text;
	return NULL;
}

BOOL
fail(u32 e)
{
	last_error = e;
	return 0;
}

BOOL
fail_errno(void)
{
	return fail(win_error(errno));
}

BOOL
fail_path(const char *path)
{
	char *dir = strdup(path), *slash = strrchr(dir, '/');
	struct stat st;

	fail_errno();
	if (last_error == ERROR_FILE_NOT_FOUND && slash != NULL &&
	    slash != dir) {
		*slash = '\0';
		if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode))
			last_error = 3;		/* ERROR_PATH_NOT_FOUND */
	}
	free(dir);
	return 0;
}

int
crt_fail(void)
{
	last_error = win_error(errno);
	crt_errno = crt_errno_of(errno);
	return -1;
}
