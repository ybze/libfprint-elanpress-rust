/* SPDX-License-Identifier: LGPL-2.1-or-later */
#define _GNU_SOURCE
#include "storage_helper.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static gboolean
fail (GError **error, const char *message)
{
  g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED, message);
  return FALSE;
}

static gboolean
io_fail (GError **error, const char *operation)
{
  int saved = errno;
  g_set_error (error, G_IO_ERROR, g_io_error_from_errno (saved), "%s: %s", operation, g_strerror (saved));
  return FALSE;
}

/* Return an owned directory fd and leaf. Never resolve a link, even when a
 * directory is swapped between validation and open. No pathname-based writes.
 */
static int
open_parent (const char *path, char **leaf, GError **error)
{
  g_autofree char *cwd = NULL;
  g_autofree char *prefix = NULL;
  g_autofree char *base = NULL;
  g_auto(GStrv) parts = NULL;
  const char *relative = path;
  int fd;
  if (geteuid () == 0) {
    fail (error, "Refusing root; run as your ordinary user.");
    return -1;
  }
  if (!path || !*path) {
    fail (error, "Storage path must be beneath private/.");
    return -1;
  }
  cwd = getcwd (NULL, 0);
  if (!cwd) {
    io_fail (error, "getcwd");
    return -1;
  }
  prefix = g_strconcat (cwd, "/", NULL);
#if ELANPRESS_INSTALLED_BUILD
  /* Relative paths and repository invocations retain the original policy. */
  if (g_path_is_absolute (path) && !g_file_test ("private", G_FILE_TEST_EXISTS) &&
      (!g_str_has_prefix (path, prefix) || !g_str_has_prefix (path + strlen (prefix), "private/"))) {
    base = g_build_filename (g_get_user_data_dir (), "elanpress-enroll-gui", NULL);
    g_free (prefix);
    prefix = g_strconcat (base, "/", NULL);
  }
#endif
  if (g_path_is_absolute (path)) {
    if (!g_str_has_prefix (path, prefix)) {
      fail (error, "Absolute path must be beneath private/ or the installed application data directory.");
      return -1;
    }
    relative = path + strlen (prefix);
  }
  parts = g_strsplit (base ? path + 1 : relative, "/", -1);
  guint count = g_strv_length (parts);
  if (count < 2 || (!base && !g_str_equal (parts[0], "private"))) {
    fail (error, "Storage path must start with private/.");
    return -1;
  }
  for (guint i = 0; i < count; i++)
    if (!*parts[i] || g_str_equal (parts[i], ".") || g_str_equal (parts[i], "..")) {
      fail (error, "Empty, '.' and '..' path components are forbidden.");
      return -1;
    }
  fd = open (base ? "/" : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) {
    io_fail (error, "open repository directory");
    return -1;
  }
  for (guint i = 0; i + 1 < count; i++) {
    int next;
    struct stat st;
    /* Never chmod ancestors of the installed application directory. */
    gboolean secure = !base;
    if (base) {
      gsize depth = 1;
      for (guint j = 0; j <= i; j++)
        depth += strlen (parts[j]) + (j < i ? 1 : 0);
      secure = depth >= strlen (base);
    }
    if (mkdirat (fd, parts[i], 0700) < 0 && errno != EEXIST) {
      io_fail (error, "create private directory");
      close (fd);
      return -1;
    }
    next = openat (fd, parts[i], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    close (fd);
    if (next < 0) {
      io_fail (error, "open private directory (symlinks forbidden)");
      return -1;
    }
    if (fstat (next, &st) < 0 || (secure && st.st_uid != geteuid ()) ||
        (!secure && st.st_uid != 0 && st.st_uid != geteuid ()) ||
        (!secure && (st.st_mode & 0022) && !(st.st_uid == 0 && (st.st_mode & S_ISVTX)))) {
      fail (error, "Private directories must be owned by the current user.");
      close (next);
      return -1;
    }
    if (secure && fchmod (next, 0700) < 0) {
      io_fail (error, "secure private directory");
      close (next);
      return -1;
    }
    fd = next;
  }
  *leaf = g_strdup (parts[count - 1]);
  return fd;
}

/* Missing is allowed; anything other than a private single-link regular file
 * fails closed (including FIFOs, links, foreign owners and permissive modes).
 */
static int
open_existing (int dir, const char *leaf, GError **error)
{
  struct stat st;
  int fd = openat (dir, leaf, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (fd < 0) {
    if (errno != ENOENT)
      io_fail (error, "open storage (symlinks forbidden)");
    return -1;
  }
  if (fstat (fd, &st) < 0 || !S_ISREG (st.st_mode) || st.st_uid != geteuid () ||
      st.st_nlink != 1 || (st.st_mode & 0777) != 0600 || st.st_size > 16 * 1024 * 1024) {
    fail (error, "Storage must be an owned, single-link regular 0600 file, at most 16 MiB.");
    close (fd);
    return -1;
  }
  return fd;
}

gboolean
gui_storage_validate (const char *path, GError **error)
{
  g_autofree char *leaf = NULL;
  g_autoptr(GError) local = NULL;
  int dir = open_parent (path, &leaf, error);
  if (dir < 0)
    return FALSE;
  int fd = open_existing (dir, leaf, &local);
  if (fd >= 0)
    close (fd);
  close (dir);
  if (local) {
    g_propagate_error (error, g_steal_pointer (&local));
    return FALSE;
  }
  return TRUE;
}

static GVariantDict *
read_dict (int dir, const char *leaf, gboolean missing_ok, GError **error)
{
  g_autoptr(GError) local = NULL;
  g_autoptr(GByteArray) bytes = g_byte_array_new ();
  g_autoptr(GVariant) variant = NULL;
  int fd = open_existing (dir, leaf, &local);
  if (fd < 0) {
    if (local) {
      g_propagate_error (error, g_steal_pointer (&local));
      return NULL;
    }
    if (missing_ok)
      return g_variant_dict_new (NULL);
    g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "No saved print; enroll first.");
    return NULL;
  }
  for (;;) {
    guint8 buffer[8192];
    ssize_t n = read (fd, buffer, sizeof buffer);
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0 || bytes->len + MAX (n, 0) > 16 * 1024 * 1024) {
      if (n < 0)
        io_fail (error, "read storage");
      else
        fail (error, "Storage exceeds 16 MiB.");
      close (fd);
      return NULL;
    }
    if (!n)
      break;
    g_byte_array_append (bytes, buffer, n);
  }
  close (fd);
  g_autoptr(GBytes) immutable = g_byte_array_free_to_bytes (g_steal_pointer (&bytes));
  variant = g_variant_ref_sink (g_variant_new_from_bytes (G_VARIANT_TYPE_VARDICT, immutable, FALSE));
  if (!g_variant_is_normal_form (variant)) {
    g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Malformed storage dictionary; not overwriting it.");
    return NULL;
  }
  return g_variant_dict_new (variant);
}

static gboolean
write_atomic (int dir, const char *leaf, const guint8 *data, gsize size, GError **error)
{
  g_autofree char *uuid = g_uuid_string_random ();
  g_autofree char *temp = g_strconcat (".enroll-", uuid, NULL);
  g_autoptr(GError) local = NULL;
  gboolean ok = FALSE;
  int existing = open_existing (dir, leaf, &local);
  if (existing >= 0)
    close (existing);
  if (local) {
    g_propagate_error (error, g_steal_pointer (&local));
    return FALSE;
  }
  int fd;
  fd = openat (dir, temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) {
    io_fail (error, "create atomic storage temporary");
    goto out;
  }
  if (fchmod (fd, 0600) < 0) {
    io_fail (error, "secure storage temporary");
    goto out;
  }
  while (size) {
    ssize_t n = write (fd, data, size);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0) {
      io_fail (error, "write storage");
      goto out;
    }
    data += n;
    size -= n;
  }
  if (fsync (fd) < 0) {
    io_fail (error, "fsync storage");
    goto out;
  }
  if (renameat (dir, temp, dir, leaf) < 0 || fsync (dir) < 0) {
    io_fail (error, "publish storage");
    goto out;
  }
  ok = TRUE;
out:
  if (fd >= 0) {
    close (fd);
    if (!ok)
      unlinkat (dir, temp, 0);
  }
  return ok;
}

gboolean
gui_storage_save (const char *path, FpPrint *print, FpFinger finger, GError **error)
{
  g_autofree char *leaf = NULL;
  g_autofree char *key = NULL;
  g_autofree guchar *serialized = NULL;
  g_autoptr(GVariantDict) dict = NULL;
  g_autoptr(GVariant) variant = NULL;
  gsize size = 0;
  gboolean ok = FALSE;
  int dir = open_parent (path, &leaf, error);
  if (dir < 0)
    return FALSE;
  dict = read_dict (dir, leaf, TRUE, error);
  if (dict && fp_print_serialize (print, &serialized, &size, error)) {
    key = g_strdup_printf ("%s/%s/%x", fp_print_get_driver (print), fp_print_get_device_id (print), finger);
    g_variant_dict_insert_value (dict, key, g_variant_new_fixed_array (G_VARIANT_TYPE_BYTE, serialized, size, 1));
    variant = g_variant_ref_sink (g_variant_dict_end (dict));
    ok = write_atomic (dir, leaf, g_variant_get_data (variant), g_variant_get_size (variant), error);
  }
  close (dir);
  return ok;
}

FpPrint *
gui_storage_load (const char *path, const char *driver, const char *device_id,
                  FpFinger finger, GError **error)
{
  g_autofree char *leaf = NULL;
  g_autofree char *key = g_strdup_printf ("%s/%s/%x", driver, device_id, finger);
  g_autoptr(GVariantDict) dict = NULL;
  g_autoptr(GVariant) value = NULL;
  int dir = open_parent (path, &leaf, error);
  if (dir < 0)
    return NULL;
  dict = read_dict (dir, leaf, FALSE, error);
  close (dir);
  if (!dict)
    return NULL;
  value = g_variant_dict_lookup_value (dict, key, G_VARIANT_TYPE ("ay"));
  if (!value) {
    g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "No saved print for this device and finger; enroll first.");
    return NULL;
  }
  gsize size;
  const guint8 *data = g_variant_get_fixed_array (value, &size, 1);
  return fp_print_deserialize (data, size, error);
}

char *
gui_storage_default_path (void)
{
#if ELANPRESS_INSTALLED_BUILD
  if (!g_file_test ("private", G_FILE_TEST_EXISTS))
    return g_build_filename (g_get_user_data_dir (), "elanpress-enroll-gui", "prints.variant", NULL);
#endif
  return g_strdup ("private/gui-enroll/test-storage.variant");
}

FpPrint *
gui_fp3_validate (const guint8 *data, gsize size, FpFinger finger, GError **error)
{
  if (finger < FP_FINGER_FIRST || finger > FP_FINGER_LAST ||
      size < 64 || size > 4 * 1024 * 1024 || memcmp (data, "FP3", 3)) {
    g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Expected a 64 byte–4 MiB FP3 print and finger 1..10.");
    return NULL;
  }
  FpPrint *print = fp_print_deserialize (data, size, error);
  if (print && (g_strcmp0 (fp_print_get_driver (print), "elanpress") ||
                g_strcmp0 (fp_print_get_device_id (print), "0") ||
                fp_print_get_finger (print) != finger)) {
    g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "FP3 driver, device-id or finger mismatch.");
    g_clear_object (&print);
  }
  return print;
}

gboolean
gui_storage_export_fp3 (const char *path, FpFinger finger, const char *output,
                        gsize *bytes_written, char **username, GError **error)
{
  if (!output || !*output)
    return fail (error, "Missing export path.");
  g_autofree char *leaf = NULL;
  g_autofree char *key = g_strdup_printf ("elanpress/0/%x", finger);
  g_autoptr(GVariantDict) dict = NULL;
  g_autoptr(GVariant) value = NULL;
  g_autoptr(FpPrint) print = NULL;
  g_autofree guint8 *serialized = NULL;
  gsize size = 0, serialized_size = 0;
  int dir = open_parent (path, &leaf, error);
  if (dir < 0)
    return FALSE;
  dict = read_dict (dir, leaf, FALSE, error);
  close (dir);
  if (!dict)
    return FALSE;
  value = g_variant_dict_lookup_value (dict, key, G_VARIANT_TYPE ("ay"));
  if (!value)
    return fail (error, "No saved print for the requested finger.");
  const guint8 *data = g_variant_get_fixed_array (value, &size, 1);
  print = gui_fp3_validate (data, size, finger, error);
  if (!print || !fp_print_serialize (print, &serialized, &serialized_size, error))
    return FALSE;
  /* Canonical upstream FP3 must survive a byte-exact round trip. */
  if (serialized_size != size || memcmp (data, serialized, size))
    return fail (error, "FP3 serialization was not byte-exact.");
  const char *user = fp_print_get_username (print);
  if (!user || !*user)
    user = g_get_user_name ();
  if (strpbrk (user, " \t\r\n=") || strpbrk (output, " \t\r\n"))
    return fail (error, "Summary username and output path must be single tokens.");
  g_clear_pointer (&leaf, g_free);
  dir = open_parent (output, &leaf, error);
  if (dir < 0)
    return FALSE;
  gboolean ok = write_atomic (dir, leaf, serialized, serialized_size, error);
  close (dir);
  if (ok) {
    if (bytes_written)
      *bytes_written = serialized_size;
    if (username)
      *username = g_strdup (user);
  }
  return ok;
}

/* Read-only validator for import: deliberately no storage writes, root check,
 * GTK, FpContext, or device construction. Safe to use on a private snapshot.
 */
gboolean
gui_fp3_validate_file (const char *path, FpFinger finger, GError **error)
{
  int fd = open (path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  struct stat st;
  if (fd < 0)
    return io_fail (error, "open FP3 (symlinks forbidden)");
  if (fstat (fd, &st) < 0 || !S_ISREG (st.st_mode) || st.st_nlink != 1 ||
      st.st_size < 64 || st.st_size > 4 * 1024 * 1024) {
    close (fd);
    return fail (error, "FP3 must be a single-link regular file, 64 bytes–4 MiB.");
  }
  g_autofree guint8 *data = g_malloc (st.st_size);
  gsize size = 0;
  while (size < (gsize) st.st_size) {
    ssize_t n = read (fd, data + size, st.st_size - size);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0) {
      close (fd);
      return fail (error, "Short FP3 read.");
    }
    size += n;
  }
  guint8 extra;
  ssize_t n;
  do { n = read (fd, &extra, 1); } while (n < 0 && errno == EINTR);
  close (fd);
  if (n != 0)
    return fail (error, "FP3 changed during read.");
  g_autoptr(FpPrint) print = gui_fp3_validate (data, size, finger, error);
  g_autofree guint8 *serialized = NULL;
  gsize serialized_size = 0;
  if (!print || !fp_print_serialize (print, &serialized, &serialized_size, error))
    return FALSE;
  if (serialized_size != size || memcmp (serialized, data, size))
    return fail (error, "FP3 serialization was not byte-exact.");
  return TRUE;
}
