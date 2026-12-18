/*
 * test-runtime-dir.c - Tests for the per-process runtime directory
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The directory is $XDG_RUNTIME_DIR/gst/<pid>-XXXXXX with a held lock;
 * the sweep removes the directories of dead owners and leaves live and
 * foreign entries alone. XDG_RUNTIME_DIR points at a private temporary
 * directory for the whole run.
 */

#include <glib.h>
#include <glib/gstdio.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

#include "util/gst-runtime-dir.h"

static gchar *test_root = NULL;

/* The name check accepts exactly "<digits>-<6 alnum or _>". */
static void
test_process_dir_name(void)
{
	g_assert_true(gst_runtime_dir_is_process_dir_name("123-abcDEF"));
	g_assert_true(gst_runtime_dir_is_process_dir_name("1-a_b_c1"));
	g_assert_false(gst_runtime_dir_is_process_dir_name("-abcdef"));
	g_assert_false(gst_runtime_dir_is_process_dir_name("123abcdef"));
	g_assert_false(gst_runtime_dir_is_process_dir_name("123-abcde"));
	g_assert_false(gst_runtime_dir_is_process_dir_name("123-abcdefg"));
	g_assert_false(gst_runtime_dir_is_process_dir_name("name.sock"));
	g_assert_false(gst_runtime_dir_is_process_dir_name("12-ab/def"));
}

/* get() creates a 0700 directory under the base, locked and live. */
static void
test_get(void)
{
	g_autofree gchar *base = NULL;
	g_autofree gchar *lock = NULL;
	g_autofree gchar *prefix = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *dir;
	GStatBuf st;

	dir = gst_runtime_dir_get(&error);
	g_assert_no_error(error);
	g_assert_nonnull(dir);
	base = gst_runtime_dir_get_base();
	prefix = g_strdup_printf("%s/%ld-", base, (long)getpid());
	g_assert_true(g_str_has_prefix(dir, prefix));
	g_assert_cmpint(g_stat(dir, &st), ==, 0);
	g_assert_cmpint(st.st_mode & 0777, ==, 0700);
	lock = g_build_filename(dir, "lock", NULL);
	g_assert_true(g_file_test(lock, G_FILE_TEST_EXISTS));
	g_assert_true(gst_runtime_dir_is_live(dir));

	/* A second call answers the same directory. */
	g_assert_cmpstr(gst_runtime_dir_get(NULL), ==, dir);
}

/* The sweep removes dead directories only. */
static void
test_sweep(void)
{
	g_autofree gchar *base = NULL;
	g_autofree gchar *dead = NULL;
	g_autofree gchar *dead_lock = NULL;
	g_autofree gchar *foreign = NULL;
	g_autofree gchar *young = NULL;
	const gchar *mine;
	gint fd;

	base = gst_runtime_dir_get_base();
	mine = gst_runtime_dir_get(NULL);
	g_assert_nonnull(mine);

	/* A dead owner: a lock file nobody holds. */
	dead = g_build_filename(base, "1-deadXX", NULL);
	g_assert_cmpint(g_mkdir_with_parents(dead, 0700), ==, 0);
	dead_lock = g_build_filename(dead, "lock", NULL);
	fd = g_open(dead_lock, O_RDWR | O_CREAT, 0600);
	g_assert_cmpint(fd, >=, 0);
	close(fd);
	g_assert_false(gst_runtime_dir_is_live(dead));
	/* A free lock only counts as stale in a directory older than a minute. */
	{
		struct utimbuf old_times;

		old_times.actime = time(NULL) - 3600;
		old_times.modtime = time(NULL) - 3600;
		g_assert_cmpint(g_utime(dead, &old_times), ==, 0);
	}

	/* Not ours to judge: a foreign name, a lock-less young directory. */
	foreign = g_build_filename(base, "notes", NULL);
	g_assert_cmpint(g_mkdir_with_parents(foreign, 0700), ==, 0);
	young = g_build_filename(base, "2-youngX", NULL);
	g_assert_cmpint(g_mkdir_with_parents(young, 0700), ==, 0);

	g_assert_cmpuint(gst_runtime_dir_sweep(base), ==, 1);
	g_assert_false(g_file_test(dead, G_FILE_TEST_EXISTS));
	g_assert_true(g_file_test(foreign, G_FILE_TEST_IS_DIR));
	g_assert_true(g_file_test(young, G_FILE_TEST_IS_DIR));
	g_assert_true(g_file_test(mine, G_FILE_TEST_IS_DIR));
	g_assert_true(gst_runtime_dir_is_live(mine));

	gst_runtime_dir_remove_tree(foreign, NULL);
	gst_runtime_dir_remove_tree(young, NULL);
}

/* remove_tree never follows a link, and a missing path is fine. */
static void
test_remove_tree(void)
{
	g_autofree gchar *outside = NULL;
	g_autofree gchar *keep = NULL;
	g_autofree gchar *tree = NULL;
	g_autofree gchar *link = NULL;
	g_autofree gchar *file = NULL;
	g_autoptr(GError) error = NULL;

	outside = g_build_filename(test_root, "outside", NULL);
	g_assert_cmpint(g_mkdir_with_parents(outside, 0700), ==, 0);
	keep = g_build_filename(outside, "keep", NULL);
	g_assert_true(g_file_set_contents(keep, "x", 1, NULL));

	tree = g_build_filename(test_root, "tree", "sub", NULL);
	g_assert_cmpint(g_mkdir_with_parents(tree, 0700), ==, 0);
	file = g_build_filename(tree, "f", NULL);
	g_assert_true(g_file_set_contents(file, "y", 1, NULL));
	link = g_build_filename(tree, "link", NULL);
	g_assert_cmpint(symlink(outside, link), ==, 0);
	g_free(tree);
	tree = g_build_filename(test_root, "tree", NULL);

	g_assert_true(gst_runtime_dir_remove_tree(tree, &error));
	g_assert_no_error(error);
	g_assert_false(g_file_test(tree, G_FILE_TEST_EXISTS));
	g_assert_true(g_file_test(keep, G_FILE_TEST_EXISTS));
	g_assert_true(gst_runtime_dir_remove_tree(tree, NULL));
}

/* cleanup() removes the directory and a later get() makes a new one. */
static void
test_cleanup(void)
{
	g_autofree gchar *first = NULL;
	const gchar *second;

	first = g_strdup(gst_runtime_dir_get(NULL));
	g_assert_nonnull(first);
	gst_runtime_dir_cleanup();
	g_assert_false(g_file_test(first, G_FILE_TEST_EXISTS));
	second = gst_runtime_dir_get(NULL);
	g_assert_nonnull(second);
	g_assert_cmpstr(second, !=, first);
	g_assert_true(gst_runtime_dir_is_live(second));
}

int
main(
	int    argc,
	char **argv
){
	gint status;

	/* A private runtime directory, set before GLib caches it. */
	test_root = g_dir_make_tmp("gst-test-runtime-XXXXXX", NULL);
	g_assert_nonnull(test_root);
	g_setenv("XDG_RUNTIME_DIR", test_root, TRUE);

	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/runtime-dir/process-dir-name", test_process_dir_name);
	g_test_add_func("/runtime-dir/get", test_get);
	g_test_add_func("/runtime-dir/sweep", test_sweep);
	g_test_add_func("/runtime-dir/remove-tree", test_remove_tree);
	g_test_add_func("/runtime-dir/cleanup", test_cleanup);
	status = g_test_run();

	gst_runtime_dir_cleanup();
	gst_runtime_dir_remove_tree(test_root, NULL);
	g_free(test_root);
	return status;
}
