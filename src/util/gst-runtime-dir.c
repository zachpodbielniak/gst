/*
 * gst-runtime-dir.c - Per-process runtime directory
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "gst-runtime-dir.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <glib/gstdio.h>

#define GST_RUNTIME_LOCK_NAME "lock"

/*
 * A lock-less process directory younger than this may still be in the
 * middle of its creation (mkdtemp, then the lock): leave it alone.
 */
#define GST_RUNTIME_STALE_UNLOCKED_SECONDS (60)

static GMutex    runtime_lock;
static gchar    *runtime_dir = NULL;   /* this process's directory */
static gint      runtime_fd = -1;      /* the held lock file */
static pid_t     runtime_owner = 0;    /* the pid that created it */
static gboolean  exit_hook = FALSE;

gchar *
gst_runtime_dir_get_base(void)
{
	return g_build_filename(g_get_user_runtime_dir(), "gst", NULL);
}

/*
 * is_process_dir_name:
 *
 * "<digits>-XXXXXX": the names g_mkdtemp() gives our process dirs.
 */
static gboolean
is_process_dir_name(const gchar *name)
{
	const gchar *p;
	gsize n;

	p = name;
	n = 0;
	while (g_ascii_isdigit(*p))
		p++;
	if (p == name || *p != '-')
		return FALSE;
	for (p++; *p != '\0'; p++, n++) {
		if (!g_ascii_isalnum(*p) && *p != '_')
			return FALSE;
	}
	return (n == 6);
}

gboolean
gst_runtime_dir_is_process_dir_name(const gchar *name)
{
	g_return_val_if_fail(name != NULL, FALSE);
	return is_process_dir_name(name);
}

gboolean
gst_runtime_dir_remove_tree(
	const gchar  *path,
	GError      **error
){
	GStatBuf st;
	GDir *dir;
	const gchar *name;
	gboolean ok;

	g_return_val_if_fail(path != NULL, FALSE);

	ok = TRUE;
	if (g_lstat(path, &st) != 0) {
		if (errno == ENOENT)
			return TRUE;
		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
			"cannot stat %s: %s", path, g_strerror(errno));
		return FALSE;
	}

	/* A link or a file goes directly; never descend through a link. */
	if (!S_ISDIR(st.st_mode)) {
		if (g_unlink(path) != 0 && errno != ENOENT) {
			g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
				"cannot remove %s: %s", path, g_strerror(errno));
			return FALSE;
		}
		return TRUE;
	}

	/*
	 * A directory: empty it depth-first, then remove it. Keep going past
	 * a failure so as much as possible is gone; report the first one.
	 */
	dir = g_dir_open(path, 0, NULL);
	if (dir != NULL) {
		while ((name = g_dir_read_name(dir)) != NULL) {
			g_autofree gchar *child = NULL;

			child = g_build_filename(path, name, NULL);
			if (!gst_runtime_dir_remove_tree(child, ok ? error : NULL))
				ok = FALSE;
		}
		g_dir_close(dir);
	}
	if (g_rmdir(path) != 0 && errno != ENOENT) {
		if (ok) {
			g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
				"cannot remove %s: %s", path, g_strerror(errno));
		}
		return FALSE;
	}
	return ok;
}

/*
 * process_dir_is_stale:
 *
 * Whether the owner of process directory @path is gone. The owner holds
 * an exclusive flock for its whole life, so taking the lock proves it is
 * gone, whatever pid namespace it ran in.
 */
static gboolean
process_dir_is_stale(const gchar *path)
{
	g_autofree gchar *lock = NULL;
	GStatBuf st;
	gboolean stale;
	gint fd;

	lock = g_build_filename(path, GST_RUNTIME_LOCK_NAME, NULL);
	fd = g_open(lock, O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0);
	if (fd < 0) {
		/* No lock file: stale only once it is clearly not being made. */
		if (errno != ENOENT || g_lstat(path, &st) != 0)
			return FALSE;
		return ((time(NULL) - st.st_mtime) > GST_RUNTIME_STALE_UNLOCKED_SECONDS);
	}
	/*
	 * A free lock in a young directory may belong to an owner between
	 * creating the file and locking it: only old ones are stale.
	 */
	stale = (flock(fd, LOCK_EX | LOCK_NB) == 0 && g_lstat(path, &st) == 0 &&
		(time(NULL) - st.st_mtime) > GST_RUNTIME_STALE_UNLOCKED_SECONDS);
	close(fd);
	return stale;
}

gboolean
gst_runtime_dir_is_live(const gchar *path)
{
	g_autofree gchar *lock = NULL;
	gboolean live;
	gint fd;

	g_return_val_if_fail(path != NULL, FALSE);

	lock = g_build_filename(path, GST_RUNTIME_LOCK_NAME, NULL);
	fd = g_open(lock, O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0);
	if (fd < 0)
		return FALSE;
	/*
	 * Taking the lock proves the owner is gone (closing the descriptor
	 * releases it again); EWOULDBLOCK means someone holds it.
	 */
	live = (flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK);
	close(fd);
	return live;
}

guint
gst_runtime_dir_sweep(const gchar *base)
{
	GDir *dir;
	const gchar *name;
	guint removed;

	g_return_val_if_fail(base != NULL, 0);

	removed = 0;
	dir = g_dir_open(base, 0, NULL);
	if (dir == NULL)
		return 0;
	while ((name = g_dir_read_name(dir)) != NULL) {
		g_autofree gchar *path = NULL;
		g_autoptr(GError) error = NULL;

		if (!is_process_dir_name(name))
			continue;
		path = g_build_filename(base, name, NULL);
		if (g_strcmp0(path, runtime_dir) == 0 || !process_dir_is_stale(path))
			continue;
		if (gst_runtime_dir_remove_tree(path, &error))
			removed++;
		else
			g_warning("gst: stale runtime directory: %s", error->message);
	}
	g_dir_close(dir);
	return removed;
}

static void
on_exit_cleanup(void)
{
	gst_runtime_dir_cleanup();
}

const gchar *
gst_runtime_dir_get(GError **error)
{
	g_autofree gchar *base = NULL;
	g_autofree gchar *template = NULL;
	g_autofree gchar *lock = NULL;
	const gchar *result;
	gint fd;

	g_mutex_lock(&runtime_lock);
	if (runtime_dir != NULL) {
		result = runtime_dir;
		g_mutex_unlock(&runtime_lock);
		return result;
	}

	/* 1. The parent, owner-only like everything else of ours there. */
	base = gst_runtime_dir_get_base();
	if (g_mkdir_with_parents(base, 0700) != 0) {
		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
			"cannot create %s: %s", base, g_strerror(errno));
		g_mutex_unlock(&runtime_lock);
		return NULL;
	}

	/*
	 * 2. A fresh, unique directory with a lock file we hold until exit.
	 *    The descriptor is close-on-exec: the shell must not keep a dead
	 *    gst's directory alive.
	 */
	template = g_strdup_printf("%s/%ld-XXXXXX", base, (long)getpid());
	if (g_mkdtemp_full(template, 0700) == NULL) {
		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
			"cannot create a runtime directory in %s: %s", base,
			g_strerror(errno));
		g_mutex_unlock(&runtime_lock);
		return NULL;
	}
	lock = g_build_filename(template, GST_RUNTIME_LOCK_NAME, NULL);
	fd = g_open(lock, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	/*
	 * Blocking: a probe (is_live, a sweep) may hold the fresh lock for a
	 * moment; it never keeps it.
	 */
	if (fd < 0 || flock(fd, LOCK_EX) != 0) {
		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
			"cannot lock %s: %s", lock, g_strerror(errno));
		if (fd >= 0)
			close(fd);
		gst_runtime_dir_remove_tree(template, NULL);
		g_mutex_unlock(&runtime_lock);
		return NULL;
	}
	runtime_fd = fd;
	runtime_owner = getpid();
	runtime_dir = (gchar *)g_steal_pointer(&template);

	/* 3. Leftovers of processes that crashed or were killed. */
	gst_runtime_dir_sweep(base);

	if (!exit_hook) {
		exit_hook = TRUE;
		atexit(on_exit_cleanup);
	}
	result = runtime_dir;
	g_mutex_unlock(&runtime_lock);
	return result;
}

void
gst_runtime_dir_cleanup(void)
{
	g_autoptr(GError) error = NULL;

	g_mutex_lock(&runtime_lock);

	/*
	 * A forked child that calls exit() (rather than _exit()) must never
	 * remove its parent's directory: only the creator cleans up.
	 */
	if (runtime_owner != 0 && runtime_owner != getpid()) {
		g_mutex_unlock(&runtime_lock);
		return;
	}
	if (runtime_dir != NULL) {
		if (!gst_runtime_dir_remove_tree(runtime_dir, &error))
			g_warning("gst: runtime directory: %s", error->message);
		g_clear_pointer(&runtime_dir, g_free);
	}
	if (runtime_fd >= 0) {
		close(runtime_fd);
		runtime_fd = -1;
	}
	runtime_owner = 0;
	g_mutex_unlock(&runtime_lock);
}
