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
  if (g_path_is_absolute (path)) {
    if (!g_str_has_prefix (path, prefix)) {
      fail (error, "Absolute storage path must be beneath this repository's private/.");
      return -1;
    }
    relative = path + strlen (prefix);
  }
  parts = g_strsplit (relative, "/", -1);
  guint count = g_strv_length (parts);
  if (count < 2 || !g_str_equal (parts[0], "private")) {
    fail (error, "Storage path must start with private/.");
    return -1;
  }
  for (guint i = 0; i < count; i++)
    if (!*parts[i] || g_str_equal (parts[i], ".") || g_str_equal (parts[i], "..")) {
      fail (error, "Empty, '.' and '..' path components are forbidden.");
      return -1;
    }
  fd = open (".", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) {
    io_fail (error, "open repository directory");
    return -1;
  }
  for (guint i = 0; i + 1 < count; i++) {
    int next;
    struct stat st;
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
    if (fstat (next, &st) < 0 || st.st_uid != geteuid ()) {
      fail (error, "Private directories must be owned by the current user.");
      close (next);
      return -1;
    }
    if (fchmod (next, 0700) < 0) {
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

gboolean
gui_storage_save (const char *path, FpPrint *print, FpFinger finger, GError **error)
{
  g_autofree char *leaf = NULL;
  g_autofree char *uuid = g_uuid_string_random ();
  g_autofree char *temp = g_strconcat (".enroll-", uuid, NULL);
  g_autofree char *key = NULL;
  g_autofree guchar *serialized = NULL;
  g_autoptr(GVariantDict) dict = NULL;
  g_autoptr(GVariant) variant = NULL;
  gsize size = 0;
  gboolean ok = FALSE;
  int dir = open_parent (path, &leaf, error), fd = -1;
  if (dir < 0)
    return FALSE;
  dict = read_dict (dir, leaf, TRUE, error);
  if (!dict || !fp_print_serialize (print, &serialized, &size, error))
    goto out;
  key = g_strdup_printf ("%s/%s/%x", fp_print_get_driver (print), fp_print_get_device_id (print), finger);
  g_variant_dict_insert_value (dict, key, g_variant_new_fixed_array (G_VARIANT_TYPE_BYTE, serialized, size, 1));
  variant = g_variant_ref_sink (g_variant_dict_end (dict));
  fd = openat (dir, temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) {
    io_fail (error, "create atomic storage temporary");
    goto out;
  }
  if (fchmod (fd, 0600) < 0) {
    io_fail (error, "secure storage temporary");
    goto out;
  }
  const guint8 *data = g_variant_get_data (variant);
  size = g_variant_get_size (variant);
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
