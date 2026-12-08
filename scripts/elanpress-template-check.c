/* Offline diagnostic only: no USB context, no file writes, no threshold changes.
 * Reads one example storage file and compares its enrolled images with the
 * unchanged elanpress matcher. Output is statistics, never image bytes. */
#include <libfprint/fprint.h>
#include "elanpress-match.h"
#include <stdio.h>
#include <math.h>
#include <string.h>

static double
neighbor_correlation (const guint8 *image, int w, int h, int dx, int dy)
{
  double a = 0, b = 0, aa = 0, bb = 0, ab = 0, n = 0;
  for (int y = 0; y < h - dy; y++)
    for (int x = 0; x < w - dx; x++)
      {
        double p = image[y * w + x], q = image[(y + dy) * w + x + dx];
        a += p; b += q; aa += p * p; bb += q * q; ab += p * q; n++;
      }
  double variance = (aa - a * a / n) * (bb - b * b / n);
  return variance > 0 ? (ab - a * b / n) / sqrt (variance) : 0;
}

/* Count the matcher's one-way Lowe-ratio candidates before geometry. */
static void
candidate_counts (const ElanpressFeatures *probe, const ElanpressFeatures *enrolled,
                  guint *count, guint *distinct)
{
  g_autofree gboolean *seen = g_new0 (gboolean, enrolled->n);
  const double ratio2 = ELANPRESS_MATCH_RATIO * ELANPRESS_MATCH_RATIO;
  *count = *distinct = 0;
  for (guint i = 0; i < probe->n; i++)
    {
      gint d1 = G_MAXINT, d2 = G_MAXINT;
      guint b1 = 0;
      for (guint j = 0; j < enrolled->n; j++)
        {
          gint distance = 0;
          for (int k = 0; k < ELANPRESS_SIFT_DESC_LEN; k++)
            {
              gint d = (gint) probe->kp[i].desc[k] - enrolled->kp[j].desc[k];
              distance += d * d;
            }
          if (distance < d1) { d2 = d1; d1 = distance; b1 = j; }
          else if (distance < d2) d2 = distance;
        }
      if (d2 == G_MAXINT || d1 >= ratio2 * d2)
        continue;
      (*count)++;
      if (!seen[b1]) { seen[b1] = TRUE; (*distinct)++; }
    }
}


int
main (int argc, char **argv)
{
  g_autoptr(GError) error = NULL;
  g_autofree gchar *contents = NULL;
  gsize length = 0;
  g_autoptr(GVariant) dict = NULL;
  g_autoptr(GVariant) entry = NULL;
  g_autoptr(GVariant) serialized = NULL;
  g_autoptr(FpPrint) print = NULL;
  g_autoptr(GVariant) data = NULL;
  g_autoptr(GVariant) images = NULL;
  guint16 version, width, height;
  g_autoptr(GPtrArray) features = g_ptr_array_new_with_free_func (
      (GDestroyNotify) elanpress_features_free);

  const char *layout = argc == 3 ? argv[2] : "stored";
  if ((argc != 2 && argc != 3) ||
      (strcmp (layout, "stored") && strcmp (layout, "reshape") && strcmp (layout, "undo-rotation")))
    {
      g_printerr ("Usage: %s storage [stored|reshape|undo-rotation]\n", argv[0]);
      return 2;
    }
  if (!g_file_get_contents (argv[1], &contents, &length, &error))
    {
      g_printerr ("Cannot read storage: %s\n", error->message);
      return 1;
    }
  dict = g_variant_ref_sink (g_variant_new_from_data (
      G_VARIANT_TYPE_VARDICT, contents, length, FALSE, NULL, NULL));
  if (!g_variant_is_normal_form (dict) || g_variant_n_children (dict) != 1)
    {
      g_printerr ("Expected a normal-form storage dictionary with one print\n");
      return 1;
    }
  entry = g_variant_get_child_value (dict, 0);
  g_variant_get_child (entry, 1, "v", &serialized);
  if (!g_variant_is_of_type (serialized, G_VARIANT_TYPE_BYTESTRING))
    {
      g_printerr ("Stored print is not a byte array\n");
      return 1;
    }
  const guint8 *bytes = g_variant_get_fixed_array (serialized, &length, 1);
  print = fp_print_deserialize (bytes, length, &error);
  if (!print)
    {
      g_printerr ("Cannot deserialize print: %s\n", error->message);
      return 1;
    }
  if (g_strcmp0 (fp_print_get_driver (print), "elanpress") != 0)
    {
      g_printerr ("Expected an elanpress print\n");
      return 1;
    }
  g_object_get (print, "fpi-data", &data, NULL);
  if (!data || !g_variant_check_format_string (data, "(qqq@aay)", FALSE))
    {
      g_printerr ("Unexpected elanpress data type\n");
      return 1;
    }
  g_variant_get (data, "(qqq@aay)", &version, &width, &height, &images);
  if (!width || !height || g_variant_n_children (images) == 0)
    return 1;
  guint raw_width = width, raw_height = height;
  if (!strcmp (layout, "reshape"))
    { width = raw_height; height = raw_width; }
  g_print ("layout=%s version=%u dimensions=%ux%u images=%zu threshold=%d\n",
           layout, version, width, height, g_variant_n_children (images),
           ELANPRESS_MATCH_MIN_PAIRS);
  for (gsize i = 0; i < g_variant_n_children (images); i++)
    {
      g_autoptr(GVariant) image = g_variant_get_child_value (images, i);
      bytes = g_variant_get_fixed_array (image, &length, 1);
      if (length != (gsize) width * height)
        return 1;
      g_autofree guint8 *transformed = NULL;
      if (!strcmp (layout, "undo-rotation"))
        {
          transformed = g_malloc (length);
          for (guint y = 0; y < raw_height; y++)
            for (guint x = 0; x < raw_width; x++)
              transformed[x * raw_height + y] = bytes[y * raw_width + x];
          bytes = transformed;
        }
      ElanpressFeatures *f = elanpress_image_features (bytes, width, height);
      g_print ("image=%zu quality=%.2f keypoints=%u neighbor-corr-x=%.3f y=%.3f\n", i + 1,
               elanpress_image_quality (bytes, length), f->n,
               neighbor_correlation (bytes, width, height, 1, 0),
               neighbor_correlation (bytes, width, height, 0, 1));
      g_ptr_array_add (features, f);
    }
  guint cross_passes = 0, cross_total = 0;
  guint min_candidates = G_MAXUINT, max_candidates = 0, enough_candidates = 0;
  guint enough_distinct = 0;
  g_print ("pairwise: rows=probe, columns=enrolled, includes self\n");
  for (guint i = 0; i < features->len; i++)
    {
      guint best_other = 0;
      g_print ("%2u:", i + 1);
      for (guint j = 0; j < features->len; j++)
        {
          guint pairs = elanpress_match_features (g_ptr_array_index (features, i),
                                                  g_ptr_array_index (features, j));
          g_print (" %3u", pairs);
          if (i != j)
            {
              guint candidates, distinct;
              candidate_counts (g_ptr_array_index (features, i),
                                g_ptr_array_index (features, j), &candidates, &distinct);
              min_candidates = MIN (min_candidates, candidates);
              max_candidates = MAX (max_candidates, candidates);
              enough_candidates += candidates >= ELANPRESS_MATCH_MIN_PAIRS;
              enough_distinct += distinct >= ELANPRESS_MATCH_MIN_PAIRS;
              best_other = MAX (best_other, pairs);
              cross_total++;
              cross_passes += pairs >= ELANPRESS_MATCH_MIN_PAIRS;
            }
        }
      g_print ("  best-other=%u\n", best_other);
    }
  g_print ("off-diagonal passes=%u/%u (not independent verification trials)\n",
           cross_passes, cross_total);
  g_print ("off-diagonal ratio candidates: range=%u..%u, >=threshold=%u/%u, "
           "distinct endpoints >=threshold=%u/%u\n", min_candidates, max_candidates,
           enough_candidates, cross_total, enough_distinct, cross_total);
  return 0;
}
