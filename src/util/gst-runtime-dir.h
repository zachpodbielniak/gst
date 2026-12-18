/*
 * gst-runtime-dir.h - Per-process runtime directory
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every gst process that needs private scratch storage (today: the
 * control socket) gets a directory `$XDG_RUNTIME_DIR/gst/<pid>-XXXXXX`
 * (mode 0700, normally a tmpfs). It holds a `lock` file that its owner
 * keeps flock()ed for its whole life; a later process removes the
 * directories whose lock it can take (their owner is gone), and the
 * control client counts a directory as a running instance only while its
 * lock is held.
 */

#ifndef GST_RUNTIME_DIR_H
#define GST_RUNTIME_DIR_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * gst_runtime_dir_get_base:
 *
 * The parent of every process directory: `$XDG_RUNTIME_DIR/gst`.
 *
 * Returns: (transfer full) (type filename): the base directory path
 */
gchar *
gst_runtime_dir_get_base(void);

/**
 * gst_runtime_dir_get:
 * @error: return location for a #GError
 *
 * Returns this process's private runtime directory, creating it (mode
 * 0700, with its held `lock` file) on first use. The first call also
 * sweeps the directories of gst processes that are gone and registers an
 * exit handler that removes the directory (see gst_runtime_dir_cleanup()).
 *
 * Returns: (transfer none) (type filename) (nullable): the directory, or
 *   %NULL with @error set when it cannot be created
 */
const gchar *
gst_runtime_dir_get(GError **error);

/**
 * gst_runtime_dir_remove_tree:
 * @path: (type filename): a file or directory
 * @error: return location for a #GError
 *
 * Removes @path and everything below it. Symbolic links are removed,
 * never followed. A missing @path is not an error.
 *
 * Returns: %TRUE when @path no longer exists
 */
gboolean
gst_runtime_dir_remove_tree(
	const gchar  *path,
	GError      **error
);

/**
 * gst_runtime_dir_sweep:
 * @base: (type filename): the directory holding process directories,
 *   normally gst_runtime_dir_get_base()
 *
 * Removes the process directories in @base whose owner is gone: their
 * `lock` file is not locked, or (an owner that died while creating it)
 * they have no `lock` file; either way only once the directory is older
 * than a minute (a fresh one may be between its creation and its lock). Entries that do
 * not look like process directories and this process's own directory are
 * left alone.
 *
 * Returns: the number of directories removed
 */
guint
gst_runtime_dir_sweep(const gchar *base);

/**
 * gst_runtime_dir_is_live:
 * @path: (type filename): a process directory
 *
 * Whether the owner of the process directory @path is alive: its `lock`
 * file exists and someone holds a flock() on it. A directory without a
 * lock file counts as not live.
 *
 * Returns: %TRUE when the lock is held
 */
gboolean
gst_runtime_dir_is_live(const gchar *path);

/**
 * gst_runtime_dir_is_process_dir_name:
 * @name: a file name
 *
 * Returns: whether @name looks like a process directory, `<pid>-XXXXXX`
 */
gboolean
gst_runtime_dir_is_process_dir_name(const gchar *name);

/**
 * gst_runtime_dir_cleanup:
 *
 * Removes this process's runtime directory and everything in it and
 * releases its lock. Runs automatically at exit() in the process that
 * created the directory (never in a forked child); a later
 * gst_runtime_dir_get() creates a fresh directory.
 */
void
gst_runtime_dir_cleanup(void);

G_END_DECLS

#endif /* GST_RUNTIME_DIR_H */
