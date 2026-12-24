/*
    This file is part of darktable,
    Copyright (C) 2010-2024 darktable developers.

    darktable is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    darktable is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with darktable.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "common/metadata.h"
#include "common/debug.h"
#include "common/collection.h"
#include "common/database.h"
#include "common/iptc_reference.h"
#include "common/undo.h"
#include "common/grouping.h"
#include "control/conf.h"
#include "views/view.h"
#include "control/signal.h"

#include <sqlite3.h>
#include <stdlib.h>

static GList *_metadata_list = NULL;

GList *dt_metadata_get_list()
{
  return _metadata_list;
}

static gint _compare_display_order(gconstpointer a, gconstpointer b)
{
  return ((dt_metadata_t *) a)->display_order - ((dt_metadata_t *) b)->display_order;
}

void dt_metadata_sort()
{
  _metadata_list = g_list_sort(_metadata_list, _compare_display_order);
}

static void _set_default_import_flag(dt_metadata_t *metadata)
{
    const char *metadata_name = dt_metadata_get_tag_subkey(metadata->tagname);
    char *setting = g_strdup_printf("plugins/lighttable/metadata/%s_flag", metadata_name);
    if(!dt_conf_key_exists(setting))
    {
      // per default should be imported - ignored if "write_sidecar_files" set
      uint32_t flag = DT_METADATA_FLAG_IMPORTED;
      dt_conf_set_int(setting, flag);
    }
    g_free(setting);
}

gboolean dt_metadata_add_metadata(dt_metadata_t *metadata)
{
  gboolean success = FALSE;

  sqlite3_stmt *stmt;
  DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
                              "INSERT INTO data.meta_data "
                              " (key, tagname, name, internal, visible, private, display_order)"
                              " VALUES(NULL, ?1, ?2, ?3, ?4, ?5, ?6)",
                              -1, &stmt, NULL);
  DT_DEBUG_SQLITE3_BIND_TEXT(stmt, 1, metadata->tagname, -1, SQLITE_TRANSIENT);
  DT_DEBUG_SQLITE3_BIND_TEXT(stmt, 2, metadata->name, -1, SQLITE_TRANSIENT);
  DT_DEBUG_SQLITE3_BIND_INT(stmt, 3, metadata->internal);
  DT_DEBUG_SQLITE3_BIND_INT(stmt, 4, metadata->visible);
  DT_DEBUG_SQLITE3_BIND_INT(stmt, 5, metadata->priv);
  DT_DEBUG_SQLITE3_BIND_INT(stmt, 6, metadata->display_order);
  sqlite3_step(stmt);
  sqlite3_finalize(stmt);

  // get the new key
  DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
                              "SELECT key FROM data.meta_data WHERE tagname = ?1", -1,
                              &stmt, NULL);
  DT_DEBUG_SQLITE3_BIND_TEXT(stmt, 1, metadata->tagname, -1, SQLITE_TRANSIENT);
  success = sqlite3_step(stmt) == SQLITE_ROW;
  if(success)
  {
    metadata->key = sqlite3_column_int(stmt, 0);
    _metadata_list = g_list_prepend(_metadata_list, metadata);
    _set_default_import_flag(metadata);
  }
  sqlite3_step(stmt);
  sqlite3_finalize(stmt);
  return success;
}

void dt_metadata_update_metadata(const dt_metadata_t *metadata)
{
  sqlite3_stmt *stmt;
  DT_DEBUG_SQLITE3_PREPARE_V2
    (dt_database_get(darktable.db),
    "UPDATE data.meta_data"
    " SET name = ?2"
    "   , visible = ?3"
    "   , private = ?4"
    "   , display_order = ?5"
    " WHERE key = ?1",
    -1, &stmt, NULL);
  DT_DEBUG_SQLITE3_BIND_INT(stmt, 1, metadata->key);
  DT_DEBUG_SQLITE3_BIND_TEXT(stmt, 2, metadata->name, -1, SQLITE_TRANSIENT);
  DT_DEBUG_SQLITE3_BIND_INT(stmt, 3, metadata->visible);
  DT_DEBUG_SQLITE3_BIND_INT(stmt, 4, metadata->priv);
  DT_DEBUG_SQLITE3_BIND_INT(stmt, 5, metadata->display_order);
  sqlite3_step(stmt);
  sqlite3_finalize(stmt);
}

static gchar *_keys_to_str(const GList *keys)
{
  GList *keys_str = NULL;
  for(const GList *key_iter = keys; key_iter; key_iter = key_iter->next)
    keys_str = g_list_prepend(keys_str, g_strdup_printf("%d", GPOINTER_TO_INT(key_iter->data)));
  gchar *str = dt_util_glist_to_str(",", keys_str);
  g_list_free_full(keys_str, g_free);
  return str;
}

uint32_t dt_metadata_count_assigned(const GList *keys)
{
  gchar *keys_str = _keys_to_str(keys);
  if(!keys_str) return 0;

  uint32_t count = 0;
  sqlite3_stmt *stmt;
  gchar *query = g_strdup_printf("SELECT COUNT(*)"
                                 " FROM main.meta_data"
                                 " WHERE key in (%s)",
                                 keys_str);
  DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
                              query,
                              -1, &stmt, NULL);
  if(sqlite3_step(stmt) == SQLITE_ROW)
    count = sqlite3_column_int(stmt, 0);
  sqlite3_finalize(stmt);
  g_free(query);
  g_free(keys_str);
  return count;
}

void dt_metadata_remove_keys(const GList *keys)
{
  gchar *keys_str = _keys_to_str(keys);
  if(!keys_str) return;

  sqlite3_stmt *stmt;
  // delete the assignments
  gchar *query = g_strdup_printf("DELETE FROM main.meta_data WHERE key IN (%s)",
                                 keys_str);
  DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
                              query,
                              -1, &stmt, NULL);
  sqlite3_step(stmt);
  sqlite3_finalize(stmt);
  g_free(query);

  // now the metadata entries
  query = g_strdup_printf("DELETE FROM data.meta_data WHERE key IN (%s)",
                          keys_str);
  DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
                              query,
                              -1, &stmt, NULL);
  sqlite3_step(stmt);
  sqlite3_finalize(stmt);
  g_free(query);
  g_free(keys_str);
}

dt_metadata_t *dt_metadata_get_metadata_by_keyid(const uint32_t keyid)
{
  for(GList *iter = _metadata_list; iter; iter = iter->next)
  {
    dt_metadata_t *metadata = (dt_metadata_t *)iter->data;
    if(metadata->key == keyid)
      return metadata;
  }
  return NULL;
}

dt_metadata_t *dt_metadata_get_metadata_by_tagname(const char *tagname)
{
  for(GList *iter = _metadata_list; iter; iter = iter->next)
  {
    dt_metadata_t *metadata = (dt_metadata_t *)iter->data;
    if(!g_strcmp0(metadata->tagname, tagname))
      return metadata;
  }
  return NULL;
}

uint32_t dt_metadata_get_keyid(const char* key)
{
  uint32_t result = -1;

  if(!key) return -1;
  for(GList *iter = _metadata_list; iter; iter = iter->next)
  {
    dt_metadata_t *metadata = (dt_metadata_t *)iter->data;
    if(strncmp(key, metadata->tagname, strlen(metadata->tagname)) == 0)
    {
      result = metadata->key;
      break;
    }
  }
  return result;
}

const char *dt_metadata_get_key(const uint32_t keyid)
{
  const char *result = NULL;

  for(GList *iter = _metadata_list; iter; iter = iter->next)
  {
    dt_metadata_t *metadata = (dt_metadata_t *)iter->data;
    if(metadata->key == keyid)
    {
      result = metadata->tagname;
      break;
    }
  }
  return result;
}

const char *dt_metadata_get_key_by_subkey(const char *subkey)
{
  const char *result = NULL;

  dt_pthread_mutex_lock(&darktable.metadata_threadsafe);
  if(subkey)
  {
    for(GList *iter = _metadata_list; iter; iter = iter->next)
    {
      dt_metadata_t *metadata = (dt_metadata_t *)iter->data;
      char *t = g_strrstr(metadata->tagname, ".");
      if(t && !g_strcmp0(t + 1, subkey))
      {
        result = metadata->tagname;
        break;
      }
    }
  }
  dt_pthread_mutex_unlock(&darktable.metadata_threadsafe);

  return result;
}

const char *dt_metadata_get_tag_subkey(const char *tagname)
{
  const char *t = g_strrstr(tagname, ".");
  if(t) return t + 1;
  return NULL;
}

static void _free_metadata_entry(dt_metadata_t *metadata, gpointer user_data)
{
  g_free(metadata->tagname);
  metadata->tagname = NULL;
  g_free(metadata->name);
  metadata->name = NULL;
}

void dt_metadata_init()
{
  sqlite3_stmt *stmt;
  // clang-format off
  DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
                          "SELECT key, tagname, name, internal, visible, private, display_order"
                          " FROM data.meta_data"
                          " ORDER BY display_order",
                          -1, &stmt, NULL);

  g_list_foreach(_metadata_list, (GFunc)_free_metadata_entry, NULL);
  _metadata_list = NULL;
  while(sqlite3_step(stmt) == SQLITE_ROW)
  {
    const int key = sqlite3_column_int(stmt, 0);
    const char *tagname = (char *)sqlite3_column_text(stmt, 1);
    const char *name = (char *)sqlite3_column_text(stmt, 2);
    const int internal = sqlite3_column_int(stmt, 3);
    const gboolean visible = (gboolean)sqlite3_column_int(stmt, 4);
    const gboolean private = (gboolean)sqlite3_column_int(stmt, 5);
    const int display_order = sqlite3_column_int(stmt, 6);

    dt_metadata_t *metadata = calloc(1, sizeof(dt_metadata_t));
    metadata->key = key;
    metadata->tagname = g_strdup(tagname);
    metadata->name = g_strdup(name);
    metadata->internal = internal;
    metadata->visible = visible;
    metadata->priv = private;
    metadata->display_order = display_order;
    _metadata_list = g_list_prepend(_metadata_list, metadata);
    _set_default_import_flag(metadata);
  }
  _metadata_list = g_list_reverse(_metadata_list);

  sqlite3_finalize(stmt);
}

typedef struct dt_undo_metadata_t
{
  dt_imgid_t imgid;
  int action;
  GList *keys;       // distinct keys the incoming list replaces
  GList *before;      // list of key/value before
  GList *after;       // list of key/value after
} dt_undo_metadata_t;

static GList *_list_find_custom(GList *list, gpointer data)
{
  for(GList *i = list; i; i = g_list_next(i))
  {
    if(i->data && !g_strcmp0(i->data, data))
      return i;
    i = g_list_next(i);
  }
  return NULL;
}

// the lists alternate (key, value); a value can be stored more than once
// per image (bag items repeat), so an undo diff is a multiplicity-aware
// comparison over pairs, not a set difference
static int _list_count_pair(const GList *pairs, const char *key, const char *value)
{
  int n = 0;
  for(const GList *i = pairs; i && i->next; i = g_list_next(i->next))
  {
    if(!g_strcmp0(i->data, key) && !g_strcmp0(i->next->data, value)) n++;
  }
  return n;
}

static gchar *_get_tb_removed_metadata_string_values(const dt_imgid_t imgid,
                                                     GList *before,
                                                     GList *after)
{
  // an OR-chain of predicates; an empty value is always removed. identical
  // stored rows cannot be addressed by value, so a surplus of stored copies
  // over wanted copies is deleted by rowid, lowest first. the rowid search
  // must stay scoped to this image: other images routinely store the same
  // key/value pairs, and an unscoped pick would delete another image's row
  // or match nothing at all here
  GString *expr = g_string_new(NULL);
  GHashTable *emitted = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for(GList *b = before; b && b->next; b = g_list_next(b->next))
  {
    const char *key = (char *)b->data;
    const char *value = (char *)b->next->data;
    if(!value[0])
    {
      g_string_append_printf(expr, "%s(key = %s AND value = '')",
                             expr->len > 0 ? " OR " : "", key);
      continue;
    }
    const char *id = g_strdup_printf("%s\x1f%s", key, value);
    if(g_hash_table_contains(emitted, id))
    {
      g_free((gpointer)id);
      continue;
    }
    const int surplus =
        _list_count_pair(before, key, value) - _list_count_pair(after, key, value);
    if(surplus > 0)
    {
      g_hash_table_add(emitted, (gpointer)id);
      char *escaped = sqlite3_mprintf("%q", value);
      g_string_append_printf(expr,
                             "%s(key = %s AND rowid IN (SELECT rowid FROM main.meta_data"
                             " WHERE id = %d AND key = %s AND value = '%s'"
                             " ORDER BY rowid LIMIT %d))",
                             expr->len > 0 ? " OR " : "", key, imgid, key, escaped,
                             surplus);
      sqlite3_free(escaped);
    }
    else
      g_free((gpointer)id);
  }
  g_hash_table_destroy(emitted);
  if(expr->len == 0)
  {
    g_string_free(expr, TRUE);
    return NULL;
  }
  return g_string_free(expr, FALSE);
}

static gchar *_get_tb_added_metadata_string_values(const dt_imgid_t imgid,
                                                   GList *before,
                                                   GList *after)
{
  GString *list = g_string_new(NULL);
  // consume stored pairs: a wanted copy matching a stored one is already
  // stored, only copies beyond that are inserted; an empty value never goes in
  GHashTable *remaining = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  for(GList *a = after; a && a->next; a = g_list_next(a->next))
  {
    const char *key = (char *)a->data;
    const char *value = (char *)a->next->data;
    if(!value[0]) continue;
    char *id = g_strdup_printf("%s\x1f%s", key, value);
    gint *rem = g_hash_table_lookup(remaining, id);
    if(!rem)
    {
      rem = g_new(gint, 1);
      *rem = _list_count_pair(before, key, value);
      g_hash_table_replace(remaining, id, rem);
      id = NULL;
    }
    if(*rem > 0)
    {
      (*rem)--;
      g_free(id);
      continue;
    }
    char *escaped = sqlite3_mprintf("%q", value);
    g_string_append_printf(list, "%s(%d, %s, '%s')",
                           list->len > 0 ? "," : "", GPOINTER_TO_INT(imgid), key, escaped);
    sqlite3_free(escaped);
    g_free(id);
  }
  g_hash_table_destroy(remaining);
  if(list->len == 0)
  {
    g_string_free(list, TRUE);
    return NULL;
  }
  return g_string_free(list, FALSE);
}

static void _bulk_remove_metadata(const dt_imgid_t imgid, const gchar *metadata_list)
{

  if(dt_is_valid_imgid(imgid) && metadata_list)
  {
    sqlite3_stmt *stmt;
    gchar *query = g_strdup_printf("DELETE FROM main.meta_data WHERE id = %d AND (%s)", imgid, metadata_list);
    DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db), query, -1, &stmt, NULL);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    g_free(query);
  }
}

static void _bulk_add_metadata(gchar *metadata_list)
{
  if(metadata_list)
  {
    sqlite3_stmt *stmt;
    gchar *query = g_strdup_printf("INSERT INTO main.meta_data (id, key, value) VALUES %s", metadata_list);
    DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db), query, -1, &stmt, NULL);
    const int rc = sqlite3_step(stmt);
    if(rc != SQLITE_DONE)
      dt_print(DT_DEBUG_ALWAYS,
               "[metadata] could not store metadata rows: %s",
               sqlite3_errmsg(dt_database_get(darktable.db)));
    sqlite3_finalize(stmt);
    g_free(query);
  }
}

typedef enum dt_tag_actions_t
{
  DT_MA_SET = 0,
  DT_MA_ADD,
  DT_MA_REMOVE,
  DT_MA_APPEND
} dt_tag_actions_t;

static void _pop_undo_execute(const dt_imgid_t imgid, GList *before, GList *after,
                              const int action, GList *keys)
{
  gchar *tobe_removed_list = NULL;
  gchar *tobe_added_list = NULL;

  if(action == DT_MA_SET)
  {
    // positional replace: the row order inside a key is its pairing with
    // the sibling members, so every touched key's rows are deleted and the
    // wanted pairs inserted in list order. the surplus/added diff cannot
    // express that: it deletes the lowest rowids and appends the new value
    // last, sliding an edited value into another position whenever the key
    // held duplicates - the groups then appear swapped after an apply
    GString *removed = g_string_new(NULL);
    GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
    for(GList *b = before; b && b->next; b = b->next->next)
    {
      const char *key = (const char *)b->data;
      if(!g_hash_table_add(seen, (gpointer)key)) continue;
      g_string_append_printf(removed, "%s(key = %s)",
                             removed->len > 0 ? " OR " : "", key);
    }
    g_hash_table_destroy(seen);

    GString *added = g_string_new(NULL);
    for(GList *a = after; a && a->next; a = a->next->next)
    {
      const char *value = (const char *)a->next->data;
      if(!value[0]) continue; // an empty value wipes its key; insert nothing
      char *escaped = sqlite3_mprintf("%q", value);
      g_string_append_printf(added, "%s(%d, %s, '%s')",
                             added->len > 0 ? "," : "", imgid, (const char *)a->data,
                             escaped);
      sqlite3_free(escaped);
    }

    tobe_removed_list = removed->len ? g_string_free(removed, FALSE)
                                     : g_string_free(removed, TRUE);
    tobe_added_list = added->len ? g_string_free(added, FALSE)
                                 : g_string_free(added, TRUE);
  }
  else if(action == DT_MA_ADD && keys)
  {
    // the incoming keys are replaced wholesale, and the row order inside a
    // key is its pairing with the sibling members: delete their rows and
    // insert the wanted pairs in list order. the surplus/added diff cannot
    // do that: it deletes the lowest rowids and appends the new value last,
    // sliding an edited value into another position whenever the key held
    // duplicates - the groups then appear swapped after an apply
    GString *removed = g_string_new(NULL);
    for(const GList *k = keys; k; k = k->next)
      g_string_append_printf(removed, "%s(key = %s)",
                             removed->len > 0 ? " OR " : "", (const char *)k->data);

    GHashTable *wanted = g_hash_table_new(g_str_hash, g_str_equal);
    for(const GList *k = keys; k; k = k->next)
      g_hash_table_add(wanted, k->data);

    GString *added = g_string_new(NULL);
    for(GList *a = after; a && a->next; a = a->next->next)
    {
      const char *value = (const char *)a->next->data;
      if(!g_hash_table_contains(wanted, a->data)) continue;
      if(!value[0]) continue; // an empty value wipes its key; insert nothing
      char *escaped = sqlite3_mprintf("%q", value);
      g_string_append_printf(added, "%s(%d, %s, '%s')",
                             added->len > 0 ? "," : "", imgid, (const char *)a->data,
                             escaped);
      sqlite3_free(escaped);
    }
    g_hash_table_destroy(wanted);

    tobe_removed_list = removed->len ? g_string_free(removed, FALSE)
                                     : g_string_free(removed, TRUE);
    tobe_added_list = added->len ? g_string_free(added, FALSE)
                                 : g_string_free(added, TRUE);
  }
  else
  {
    tobe_removed_list = _get_tb_removed_metadata_string_values(imgid, before, after);
    tobe_added_list = _get_tb_added_metadata_string_values(imgid, before, after);
  }

  _bulk_remove_metadata(imgid, tobe_removed_list);
  _bulk_add_metadata(tobe_added_list);

  g_free(tobe_removed_list);
  g_free(tobe_added_list);
}

static void _pop_undo(gpointer user_data,
                      const dt_undo_type_t type,
                      dt_undo_data_t data,
                      const dt_undo_action_t action,
                      GList **imgs)
{
  if(type == DT_UNDO_METADATA)
  {
    for(GList *list = (GList *)data; list; list = g_list_next(list))
    {
      dt_undo_metadata_t *undometadata = list->data;

      GList *before = (action == DT_ACTION_UNDO) ? undometadata->after : undometadata->before;
      GList *after = (action == DT_ACTION_UNDO) ? undometadata->before : undometadata->after;
      _pop_undo_execute(undometadata->imgid, before, after, undometadata->action,
                        undometadata->keys);
      *imgs = g_list_prepend(*imgs, GINT_TO_POINTER(undometadata->imgid));
    }

    DT_CONTROL_SIGNAL_RAISE(DT_SIGNAL_MOUSE_OVER_IMAGE_CHANGE);
    DT_CONTROL_SIGNAL_RAISE(DT_SIGNAL_METADATA_CHANGED);
  }
}

GList *dt_metadata_get_list_id(const dt_imgid_t imgid)
{
  GList *metadata = NULL;
  if(!dt_is_valid_imgid(imgid))
    return NULL;

  sqlite3_stmt *stmt;
  DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
                              "SELECT key, value FROM main.meta_data WHERE id=?1", -1, &stmt, NULL);
  DT_DEBUG_SQLITE3_BIND_INT(stmt, 1, imgid);
  while(sqlite3_step(stmt) == SQLITE_ROW)
  {
    const gchar *value = (const char *)sqlite3_column_text(stmt, 1);
    gchar *ckey = g_strdup_printf("%d", sqlite3_column_int(stmt, 0));
    gchar *cvalue = g_strdup(value ? value : ""); // to avoid NULL value
    metadata = g_list_append(metadata, (gpointer)ckey);
    metadata = g_list_append(metadata, (gpointer)cvalue);
  }
  sqlite3_finalize(stmt);
  return metadata;
}

static void _undo_metadata_free(gpointer data)
{
  dt_undo_metadata_t *metadata = (dt_undo_metadata_t *)data;
  g_list_free_full(metadata->keys, g_free);
  g_list_free_full(metadata->before, g_free);
  g_list_free_full(metadata->after, g_free);
  g_free(metadata);
}

static void _metadata_undo_data_free(gpointer data)
{
  GList *l = (GList *)data;
  g_list_free_full(l, _undo_metadata_free);
}

gchar *_cleanup_metadata_value(const gchar *value)
{
  char *v = NULL;
  char *c = NULL;
  if(value && value[0])
  {
    v = g_strdup(value);
    c = v + strlen(v) - 1;
    while(c >= v && *c == ' ') *c-- = '\0';
    c = v;
    while(*c == ' ') c++;
  }
  c = g_strdup(c ? c : ""); // avoid NULL value
  g_free(v);
  return c;
}

GList *dt_metadata_get_lock(const dt_imgid_t imgid,
                            const char *key,
                            uint32_t *count)
{
  GList *res = NULL;
  dt_pthread_mutex_lock(&darktable.metadata_threadsafe);
  res = dt_metadata_get(imgid, key, count);
  dt_pthread_mutex_unlock(&darktable.metadata_threadsafe);

  return res;
}

GList *dt_metadata_get(const dt_imgid_t imgid,
                       const char *key,
                       uint32_t *count)
{
  GList *result = NULL;
  sqlite3_stmt *stmt;
  uint32_t local_count = 0;

  const int keyid = dt_metadata_get_keyid(key);
  // key not found in db. Maybe it's one of our "special" keys (rating, tags and colorlabels)?
  if(keyid == -1)
  {
    if(strncmp(key, "Xmp.xmp.Rating", 14) == 0)
    {
      if(!dt_is_valid_imgid(imgid))
      {
        // clang-format off
        DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db), "SELECT flags FROM main.images WHERE id IN "
                                                                   "(SELECT imgid FROM main.selected_images)",
                                    -1, &stmt, NULL);
        // clang-format on
      }
      else // single image under mouse cursor
      {
        DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db), "SELECT flags FROM main.images WHERE id = ?1",
                                    -1, &stmt, NULL);
        DT_DEBUG_SQLITE3_BIND_INT(stmt, 1, imgid);
      }
      while(sqlite3_step(stmt) == SQLITE_ROW)
      {
        local_count++;
        int stars = sqlite3_column_int(stmt, 0);
        stars = (stars & 0x7) - 1;
        result = g_list_prepend(result, GINT_TO_POINTER(stars));
      }
      sqlite3_finalize(stmt);
    }
    else if(strncmp(key, "Xmp.dc.subject", 14) == 0)
    {
      if(!dt_is_valid_imgid(imgid))
      {
        // clang-format off
        DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
                                    "SELECT name FROM data.tags t JOIN main.tagged_images i ON "
                                    "i.tagid = t.id WHERE imgid IN "
                                    "(SELECT imgid FROM main.selected_images)",
                                    -1, &stmt, NULL);
        // clang-format on
      }
      else // single image under mouse cursor
      {
        // clang-format off
        DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
                                    "SELECT name FROM data.tags t JOIN main.tagged_images i ON "
                                    "i.tagid = t.id WHERE imgid = ?1",
                                    -1, &stmt, NULL);
        // clang-format on
        DT_DEBUG_SQLITE3_BIND_INT(stmt, 1, imgid);
      }
      while(sqlite3_step(stmt) == SQLITE_ROW)
      {
        local_count++;
        result = g_list_prepend(result, g_strdup((char *)sqlite3_column_text(stmt, 0)));
      }
      sqlite3_finalize(stmt);
    }
    else if(strncmp(key, "Xmp.darktable.colorlabels", 25) == 0)
    {
      if(!dt_is_valid_imgid(imgid))
      {
        // clang-format off
        DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
                                    "SELECT color FROM main.color_labels WHERE imgid IN "
                                    "(SELECT imgid FROM main.selected_images)",
                                    -1, &stmt, NULL);
        // clang-format on
      }
      else // single image under mouse cursor
      {
        DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
                                    "SELECT color FROM main.color_labels WHERE imgid=?1 ORDER BY color",
                                    -1, &stmt, NULL);
        DT_DEBUG_SQLITE3_BIND_INT(stmt, 1, imgid);
      }
      while(sqlite3_step(stmt) == SQLITE_ROW)
      {
        local_count++;
        result = g_list_prepend(result, GINT_TO_POINTER(sqlite3_column_int(stmt, 0)));
      }
      sqlite3_finalize(stmt);
    }
    if(count != NULL) *count = local_count;
    return g_list_reverse(result);
  }

  // So we got this far -- it has to be a generic key-value entry from meta_data
  if(!dt_is_valid_imgid(imgid))
  {
    // clang-format off
    DT_DEBUG_SQLITE3_PREPARE_V2
      (dt_database_get(darktable.db),
       "SELECT value FROM main.meta_data WHERE id IN "
       "(SELECT imgid FROM main.selected_images) AND key = ?1 ORDER BY value",
       -1, &stmt, NULL);
    // clang-format on
    DT_DEBUG_SQLITE3_BIND_INT(stmt, 1, keyid);
  }
  else // single image under mouse cursor
  {
    DT_DEBUG_SQLITE3_PREPARE_V2
      (dt_database_get(darktable.db),
       "SELECT value FROM main.meta_data WHERE id = ?1 AND key = ?2", -1,
       &stmt, NULL);
    DT_DEBUG_SQLITE3_BIND_INT(stmt, 1, imgid);
    DT_DEBUG_SQLITE3_BIND_INT(stmt, 2, keyid);
  }
  while(sqlite3_step(stmt) == SQLITE_ROW)
  {
    local_count++;
    char *value = (char *)sqlite3_column_text(stmt, 0);
    result = g_list_prepend(result, g_strdup(value ? value : "")); // to avoid NULL value
  }
  sqlite3_finalize(stmt);
  if(count != NULL) *count = local_count;
  return g_list_reverse(result);  // list was built in reverse order, so un-reverse it
}

// pairs are (key, value); keys present in `metadata` have their stored
// values replaced wholesale by the incoming ones, other keys are untouched.
// this is what makes editing one of several values for a key safe: the
// untouched siblings ride along in the incoming set instead of being
// compared per key (the first-match replace this replaces dropped whichever
// pair happened to come first).
static void _metadata_add_metadata_to_list(GList **list,
                                           const GList *metadata)
{
  GHashTable *replaced_keys = g_hash_table_new(g_str_hash, g_str_equal);
  GList *incoming = NULL;

  for(const GList *m = metadata; m && m->next; m = g_list_next(m->next))
  {
    const char *key = (const char *)m->data;
    g_hash_table_add(replaced_keys, (gpointer)key);

    incoming = g_list_append(incoming, (gpointer)m->data);
    incoming = g_list_append(incoming, (gpointer)m->next->data);
  }

  // drop the stored pairs of every replaced key. g_list_free() frees the
  // whole chain from the node onward, so each removed node is detached
  // (next = NULL) before it is freed, or the survivors get freed with it
  GList **lpp = list;
  while(*lpp)
  {
    GList *cur = *lpp;
    if(g_hash_table_contains(replaced_keys, (const char *)cur->data))
    {
      GList *vnode = cur->next;
      *lpp = vnode ? vnode->next : NULL;
      g_free(cur->data);
      if(vnode)
      {
        g_free(vnode->data);
        vnode->next = NULL;
        g_list_free(vnode);
      }
      cur->next = NULL;
      g_list_free(cur);
    }
    else
      lpp = &(cur->next);
  }

  for(const GList *i = incoming; i && i->next; i = g_list_next(i->next))
  {
    *list = g_list_append(*list, g_strdup((const char *)i->data));
    *list = g_list_append(*list, g_strdup((const char *)i->next->data));
  }

  g_list_free(incoming);
  g_hash_table_unref(replaced_keys);
}

static void _metadata_remove_metadata_from_list(GList **list,
                                                const GList *metadata)
{
  // caution: metadata is a simple list here
  for(const GList *m = metadata; m; m = g_list_next(m))
  {
    GList *same_key = _list_find_custom(*list, m->data);
    if(same_key)
    {
      // same key for that image - remove metadata item
      GList *same2 = g_list_next(same_key);
      *list = g_list_remove_link(*list, same_key);
      g_free(same_key->data);
      g_list_free(same_key);
      *list = g_list_remove_link(*list, same2);
      g_free(same2->data);
      g_list_free(same2);
    }
  }
}

static void _metadata_execute(const GList *imgs,
                              const GList *metadata,
                              GList **undo,
                              const gboolean undo_on,
                              const gint action)
{
  for(const GList *images = imgs; images; images = g_list_next(images))
  {
    const dt_imgid_t imgid = GPOINTER_TO_INT(images->data);

    dt_undo_metadata_t *undometadata = malloc(sizeof(dt_undo_metadata_t));
    undometadata->imgid = imgid;
    undometadata->action = action;
    undometadata->keys = NULL;
    undometadata->before = dt_metadata_get_list_id(imgid);
    switch(action)
    {
      case DT_MA_SET:
        undometadata->after = metadata ? g_list_copy_deep((GList *)metadata, (GCopyFunc)g_strdup, NULL) : NULL;
        break;
      case DT_MA_ADD:
        undometadata->after = g_list_copy_deep(undometadata->before, (GCopyFunc)g_strdup, NULL);
        _metadata_add_metadata_to_list(&undometadata->after, metadata);
        break;
      case DT_MA_APPEND:
        // unlike DT_MA_ADD this keeps the stored values of a key: an import
        // delivers one pair per bag item and must not let item n wipe item
        // n-1. the stored rows cover the first stored occurrence of a pair;
        // further items of the same pair inside this batch are distinct rows
        // and must survive, so an occurrence is skipped only while the batch
        // has seen fewer of this pair than the store already holds. that
        // keeps a re-read of the same xmp a no-op without collapsing the
        // duplicates a bag legitimately carries
        undometadata->after = g_list_copy_deep(undometadata->before, (GCopyFunc)g_strdup, NULL);
        // the pair strings are the keys: they need a destroy notify, and the
        // counts are plain integers held in the pointer, so not a value one
        GHashTable *seen_pairs =
            g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
        for(const GList *m = metadata; m && m->next; m = m->next->next)
        {
          const char *key = (const char *)m->data;
          const char *value = (const char *)m->next->data;
          char *pair = g_strdup_printf("%s\x1f%s", key, value);
          const int seen = GPOINTER_TO_INT(g_hash_table_lookup(seen_pairs, pair));
          g_hash_table_replace(seen_pairs, pair, GINT_TO_POINTER(seen + 1));
          if(seen < _list_count_pair(undometadata->before, key, value))
            continue;
          undometadata->after = g_list_append(undometadata->after, g_strdup(key));
          undometadata->after = g_list_append(undometadata->after, g_strdup(value));
        }
        g_hash_table_destroy(seen_pairs);
        break;
      case DT_MA_REMOVE:
        undometadata->after = g_list_copy_deep(undometadata->before, (GCopyFunc)g_strdup, NULL);
        _metadata_remove_metadata_from_list(&undometadata->after, metadata);
        break;
      default:
        undometadata->after = g_list_copy_deep(undometadata->before, (GCopyFunc)g_strdup, NULL);
        break;
    }

    if(action == DT_MA_SET || action == DT_MA_ADD)
    {
      // the keys the incoming list replaces; the apply deletes their rows
      // wholesale and reinserts the wanted pairs in order
      GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
      for(const GList *m = metadata; m && m->next; m = m->next->next)
      {
        const char *key = (const char *)m->data;
        if(g_hash_table_contains(seen, key)) continue;
        g_hash_table_add(seen, (gpointer)key);
        undometadata->keys = g_list_append(undometadata->keys, g_strdup(key));
      }
      g_hash_table_destroy(seen);
    }

    _pop_undo_execute(imgid, undometadata->before, undometadata->after, action,
                      undometadata->keys);

    if(undo_on)
      *undo = g_list_append(*undo, undometadata);
    else
      _undo_metadata_free(undometadata);
  }
}

void dt_metadata_set(const dt_imgid_t imgid,
                     const char *key,
                     const char *value,
                     const gboolean undo_on)
{
  if(!key) return;

  int keyid = dt_metadata_get_keyid(key);
  if(keyid != -1) // known key
  {
    GList *imgs = NULL;
    if(!dt_is_valid_imgid(imgid))
      imgs = dt_act_on_get_images(TRUE, TRUE, FALSE);
    else
      imgs = g_list_prepend(imgs, GINT_TO_POINTER(imgid));
    if(!g_list_is_empty(imgs))
    {
      GList *undo = NULL;
      if(undo_on) dt_undo_start_group(darktable.undo, DT_UNDO_METADATA);

      const gchar *ckey = g_strdup_printf("%d", keyid);
      const gchar *cvalue = _cleanup_metadata_value(value);
      GList *metadata = NULL;
      metadata = g_list_append(metadata, (gpointer)ckey);
      metadata = g_list_append(metadata, (gpointer)cvalue);

      _metadata_execute(imgs, metadata, &undo, undo_on, DT_MA_ADD);

      g_list_free_full(metadata, g_free);
      g_list_free(imgs);
      if(undo_on)
      {
        dt_undo_record(darktable.undo, NULL, DT_UNDO_METADATA, undo, _pop_undo, _metadata_undo_data_free);
        dt_undo_end_group(darktable.undo);
      }
    }
  }
}

void dt_metadata_set_import_lock(const dt_imgid_t imgid, const char *key, const char *value)
{
  dt_pthread_mutex_lock(&darktable.metadata_threadsafe);
  dt_metadata_set_import(imgid, key, value);
  dt_pthread_mutex_unlock(&darktable.metadata_threadsafe);
}

void dt_metadata_set_import(const dt_imgid_t imgid, const char *key, const char *value)
{
  if(!key || !dt_is_valid_imgid(imgid)) return;

  const dt_metadata_t *md = dt_metadata_get_metadata_by_tagname(key);

  if(md) // known key
  {
    gboolean imported = (dt_image_get_xmp_mode() != DT_WRITE_XMP_NEVER);
    if(!imported && !md->internal)
    {
      const gchar *name = dt_metadata_get_tag_subkey(md->tagname);
      char *setting = g_strdup_printf("plugins/lighttable/metadata/%s_flag", name);
      imported = dt_conf_get_int(setting) & DT_METADATA_FLAG_IMPORTED;
      g_free(setting);
    }
    if(imported)
    {
      GList *imgs = NULL;
      imgs = g_list_prepend(imgs, GINT_TO_POINTER(imgid));
      if(!g_list_is_empty(imgs))
      {
        GList *undo = NULL;

        const gchar *ckey = g_strdup_printf("%d", md->key);
        const gchar *cvalue = _cleanup_metadata_value(value);
        GList *metadata = NULL;
        metadata = g_list_append(metadata, (gpointer)ckey);
        metadata = g_list_append(metadata, (gpointer)cvalue);

        _metadata_execute(imgs, metadata, &undo, FALSE, DT_MA_APPEND);

        g_list_free_full(metadata, g_free);
        g_list_free(imgs);
      }
    }
  }
}

// imports one source's values for a struct member key as the key's complete
// stored list. the per-value append import cannot express that across passes:
// a second pass over the same file piles copies onto the first pass's copies.
// replacement converges - whatever passes run, the stored list ends up the
// source's list, and identical values across bag items keep their positional
// multiplicity
void dt_metadata_set_import_values(const dt_imgid_t imgid,
                                   const char *key,
                                   const GList *values)
{
  if(!key || !values || !dt_is_valid_imgid(imgid)) return;

  const dt_metadata_t *md = dt_metadata_get_metadata_by_tagname(key);
  if(!md) return;

  gboolean imported = (dt_image_get_xmp_mode() != DT_WRITE_XMP_NEVER);
  if(!imported && !md->internal)
  {
    const gchar *name = dt_metadata_get_tag_subkey(md->tagname);
    char *setting = g_strdup_printf("plugins/lighttable/metadata/%s_flag", name);
    imported = dt_conf_get_int(setting) & DT_METADATA_FLAG_IMPORTED;
    g_free(setting);
  }
  if(!imported) return;

  GList *imgs = g_list_prepend(NULL, GINT_TO_POINTER(imgid));
  GList *undo = NULL;
  char *ckey = g_strdup_printf("%d", md->key);

  // keep the stored pairs of every other key; this key is replaced wholesale
  GList *after = NULL;
  GList *before = dt_metadata_get_list_id(imgid);
  for(GList *b = before; b && b->next; b = b->next->next)
  {
    if(!g_strcmp0((const char *)b->data, ckey)) continue;
    after = g_list_append(after, g_strdup((const char *)b->data));
    after = g_list_append(after, g_strdup((const char *)b->next->data));
  }
  for(const GList *v = values; v; v = v->next)
  {
    after = g_list_append(after, g_strdup(ckey));
    after = g_list_append(after,
                          g_strdup(_cleanup_metadata_value((const char *)v->data)));
  }
  g_list_free_full(before, g_free);
  g_free(ckey);

  _metadata_execute(imgs, after, &undo, FALSE, DT_MA_SET);

  g_list_free_full(after, g_free);
  g_list_free(imgs);
}

void dt_metadata_set_list(const GList *imgs, GList *key_value, const gboolean undo_on)
{
  GList *metadata = NULL;
  GList *kv = key_value;

  dt_pthread_mutex_lock(&darktable.metadata_threadsafe);
  while(kv)
  {
    const gchar *key = (const gchar *)kv->data;
    const int keyid = dt_metadata_get_keyid(key);
    if(keyid != -1) // known key
    {
      const gchar *ckey = g_strdup_printf("%d", keyid);
      kv = g_list_next(kv);
      const gchar *value = (const gchar *)kv->data;
      kv = g_list_next(kv);
      if(value)
      {
        metadata = g_list_append(metadata, (gchar *)ckey);
        metadata = g_list_append(metadata, _cleanup_metadata_value(value));
      }
    }
    else
    {
      kv = g_list_next(kv);
      kv = g_list_next(kv);
    }
  }
  dt_pthread_mutex_unlock(&darktable.metadata_threadsafe);

  if(metadata && imgs)
  {
    GList *undo = NULL;
    if(undo_on) dt_undo_start_group(darktable.undo, DT_UNDO_METADATA);

    _metadata_execute(imgs, metadata, &undo, undo_on, DT_MA_ADD);

    if(undo_on)
    {
      dt_undo_record(darktable.undo, NULL,
                     DT_UNDO_METADATA, undo, _pop_undo, _metadata_undo_data_free);
      dt_undo_end_group(darktable.undo);
    }

    g_list_free_full(metadata, g_free);
  }
}

GList *dt_metadata_get_counts(const char *images)
{
  GList *counts = NULL;
  sqlite3_stmt *stmt;
  // clang-format off
  gchar *query = g_strdup_printf(
                          "SELECT key, value, COUNT(id)"
                          " FROM main.meta_data"
                          " WHERE id IN (%s)"
                          " GROUP BY key, value"
                          " ORDER BY key, MIN(rowid)",
                          images);
  // clang-format on
  DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db), query, -1, &stmt, NULL);

  while(sqlite3_step(stmt) == SQLITE_ROW)
  {
    if(sqlite3_column_bytes(stmt, 1))
    {
      dt_metadata_count_t *c = g_malloc(sizeof(dt_metadata_count_t));
      c->key = (uint32_t)sqlite3_column_int(stmt, 0);
      c->value = g_strdup((char *)sqlite3_column_text(stmt, 1));
      c->count = (uint32_t)sqlite3_column_int(stmt, 2);
      counts = g_list_prepend(counts, c);
    }
  }
  sqlite3_finalize(stmt);
  g_free(query);
  return g_list_reverse(counts);
}

void dt_metadata_count_free(gpointer data)
{
  dt_metadata_count_t *c = data;
  g_free(c->value);
  g_free(c);
}

static GPtrArray *_gathered_definitions(void)
{
  GHashTable *blocks = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  GPtrArray *block_order = g_ptr_array_new();
  for(GList *i = dt_metadata_get_list(); i; i = i->next)
  {
    dt_metadata_t *md = i->data;
    const char *slash = strchr(md->tagname, '/');
    char *fam = slash ? g_strndup(md->tagname, slash - md->tagname)
                      : g_strdup(md->tagname);
    GPtrArray *members = g_hash_table_lookup(blocks, fam);
    if(!members)
    {
      members = g_ptr_array_new();
      g_hash_table_replace(blocks, g_strdup(fam), members);
      g_ptr_array_add(block_order, members);
    }
    g_ptr_array_add(members, md);
    g_free(fam);
  }

  GPtrArray *out = g_ptr_array_new();
  for(guint b = 0; b < block_order->len; b++)
  {
    GPtrArray *members = block_order->pdata[b];
    for(guint m = 0; m < members->len; m++)
      g_ptr_array_add(out, members->pdata[m]);
    g_ptr_array_free(members, TRUE);
  }
  g_ptr_array_free(block_order, TRUE);
  g_hash_table_destroy(blocks);
  return out;
}

// whether a plain (non-struct) tag may hold several stored values: the IPTC
// reference marks the multi-occurrence tops; unknown tags stay single-valued
static gboolean _plan_tag_is_multi(const char *tagname)
{
  dt_ipmd_tag_info_t info = { 0 };
  return dt_ipmd_tag_lookup(tagname, &info) && info.top
      && g_strcmp0(info.top->propoccurrence, "multi") == 0;
}

static GList *_plan_append(GList *rows, const dt_metadata_plan_kind_t kind,
                           dt_metadata_t *def, const char *value,
                           const gboolean has_value, const int count,
                           const int instance, const gboolean multi)
{
  dt_metadata_plan_row_t *r = g_malloc0(sizeof(dt_metadata_plan_row_t));
  r->kind = kind;
  r->key = def->key;
  r->def = def;
  r->name = g_strdup(def->name);
  if(has_value && value)
  {
    r->value = g_strdup(value);
    r->has_value = TRUE;
  }
  r->count = count;
  r->instance = instance;
  r->multi = multi;
  return g_list_append(rows, r);
}

static GList *_plan_append_header(GList *rows, const char *name, const char *family,
                                  const int instance, const gboolean multi)
{
  dt_metadata_plan_row_t *r = g_malloc0(sizeof(dt_metadata_plan_row_t));
  r->kind = DT_MD_PLAN_FAMILY;
  r->name = g_strdup(name);
  r->family = g_strdup(family);
  r->instance = instance;
  r->multi = multi;
  return g_list_append(rows, r);
}

static void _plan_free_texts(gpointer key, gpointer value, gpointer user_data)
{
  (void)key;
  (void)user_data;
  g_list_free_full((GList *)value, g_free);
}

GList *dt_metadata_plan(const GList *counts, const int imgs_count,
                        GHashTable *visible_keys)
{
  // the multi-occurrence flags below come from the IPTC reference; the old
  // editor paths ensured it lazily per branch, the plan needs it upfront
  dt_iptc_reference_ensure_loaded();

  // the value lists and occurrence counts of the acting images, exactly as
  // the editor's gui_update builds them, so both panels pair Bag items the
  // same way
  GHashTable *texts = g_hash_table_new(NULL, NULL);
  GHashTable *occurrences = g_hash_table_new(NULL, NULL);

  for(const GList *it = counts; it; it = it->next)
  {
    const dt_metadata_count_t *c = it->data;
    GList *list = g_hash_table_lookup(texts, GINT_TO_POINTER(c->key));
    // append, not prepend: the query orders values by first insertion, and
    // that is the order the xmp writer pairs Bag items in
    for(uint32_t rep = 0; rep < c->count; rep++)
      list = g_list_append(list, g_strdup(c->value));
    g_hash_table_replace(texts, GINT_TO_POINTER(c->key), list);
    g_hash_table_replace(occurrences, GINT_TO_POINTER(c->key),
                         GINT_TO_POINTER((c->count >= (uint32_t)imgs_count) ? 2 : 1));
  }

  GList *rows = NULL;
  GPtrArray *defs = _gathered_definitions();

  for(guint k = 0; k < defs->len;)
  {
    dt_metadata_t *md = defs->pdata[k];
    if(md->internal)
    {
      k++;
      continue;
    }

    const char *slash = strchr(md->tagname, '/');
    if(!slash)
    {
      if(!visible_keys || g_hash_table_contains(visible_keys, GINT_TO_POINTER(md->key)))
      {
        const GList *list = g_hash_table_lookup(texts, GINT_TO_POINTER(md->key));
        const int count =
            GPOINTER_TO_INT(g_hash_table_lookup(occurrences, GINT_TO_POINTER(md->key)));
        const gboolean multi = _plan_tag_is_multi(md->tagname);

        rows = _plan_append(rows, DT_MD_PLAN_TAG, md, list ? (const char *)list->data
                                                            : NULL,
                            list != NULL, count, 0, multi);
        // the repeated rows only make sense for one image; a selection shows
        // one row per tag, like the editor does
        if(imgs_count == 1 && list && list->next)
          for(const GList *t = list->next; t; t = t->next)
            rows = _plan_append(rows, DT_MD_PLAN_TAG, md, (const char *)t->data, TRUE,
                                count, 0, multi);
      }
      k++;
      continue;
    }

    // the contiguous run of one family: its members are the record's columns
    GList *members = NULL;
    int instances = 1;
    guint k2 = k;
    for(; k2 < defs->len;)
    {
      dt_metadata_t *member = defs->pdata[k2];
      if(member->internal)
      {
        k2++;
        continue;
      }
      const char *s = strchr(member->tagname, '/');
      if(!s || strncmp(member->tagname, md->tagname, slash - md->tagname) != 0) break;

      if(!visible_keys || g_hash_table_contains(visible_keys, GINT_TO_POINTER(member->key)))
      {
        members = g_list_append(members, (gpointer)member);
        if(imgs_count == 1)
        {
          const GList *t = g_hash_table_lookup(texts, GINT_TO_POINTER(member->key));
          const int len = g_list_length((GList *)t);
          if(len > instances) instances = len;
        }
      }
      k2++;
    }

    if(members)
    {
      dt_ipmd_tag_info_t info = { 0 };
      gboolean multi = FALSE;
      char *header_name = g_strdup(((dt_metadata_t *)members->data)->tagname);
      if(dt_ipmd_tag_lookup(md->tagname, &info) && info.top)
      {
        if(info.top->name)
        {
          g_free(header_name);
          header_name = g_strdup(info.top->name);
        }
        multi = g_strcmp0(info.top->propoccurrence, "multi") == 0;
      }
      char *family = g_strndup(md->tagname, slash - md->tagname);

      for(int instance = 0; instance < instances; instance++)
      {
        rows = _plan_append_header(rows, header_name, family, instance, multi);

        for(const GList *m = members; m; m = m->next)
        {
          dt_metadata_t *member = (dt_metadata_t *)m->data;
          const GList *t = g_hash_table_lookup(texts, GINT_TO_POINTER(member->key));
          const GList *node = g_list_nth((GList *)t, instance);
          const int count =
              GPOINTER_TO_INT(g_hash_table_lookup(occurrences, GINT_TO_POINTER(member->key)));
          rows = _plan_append(rows, DT_MD_PLAN_MEMBER, member,
                              node ? (const char *)node->data : NULL, node != NULL,
                              count, instance, FALSE);
        }
      }

      g_list_free(members);
      g_free(header_name);
      g_free(family);
    }

    k = k2;
  }

  g_ptr_array_free(defs, TRUE);
  g_hash_table_foreach(texts, _plan_free_texts, NULL);
  g_hash_table_destroy(texts);
  g_hash_table_destroy(occurrences);
  return rows;
}

void dt_metadata_plan_free(gpointer data)
{
  dt_metadata_plan_row_t *r = data;
  g_free(r->name);
  g_free(r->value);
  g_free(r->family);
  g_free(r);
}

GList *dt_metadata_get_versions(const dt_filmid_t film_id, const char *filename)
{
  GList *versions = NULL;
  sqlite3_stmt *stmt;
  // clang-format off
  DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
                              "SELECT i.version, i.id, m.value"
                              " FROM images AS i"
                              " LEFT JOIN meta_data AS m ON m.id = i.id"
                              " AND m.key = (SELECT key FROM data.meta_data WHERE tagname = 'Xmp.darktable.version_name')"
                              " WHERE film_id = ?1 AND filename = ?2"
                              " ORDER BY i.version",
                              -1, &stmt, NULL);
  // clang-format on
  DT_DEBUG_SQLITE3_BIND_INT(stmt, 1, film_id);
  DT_DEBUG_SQLITE3_BIND_TEXT(stmt, 2, filename, -1, SQLITE_TRANSIENT);

  while(sqlite3_step(stmt) == SQLITE_ROW)
  {
    dt_metadata_version_t *v = g_malloc(sizeof(dt_metadata_version_t));
    v->version = sqlite3_column_int(stmt, 0);
    v->imgid = sqlite3_column_int(stmt, 1);
    v->name = g_strdup((char *)sqlite3_column_text(stmt, 2));
    versions = g_list_prepend(versions, v);
  }
  sqlite3_finalize(stmt);
  return g_list_reverse(versions);
}

void dt_metadata_version_free(gpointer data)
{
  dt_metadata_version_t *v = data;
  g_free(v->name);
  g_free(v);
}

void dt_metadata_clear(const GList *imgs, const gboolean undo_on)
{
  // do not clear internal or hidden metadata
  GList *metadata = NULL;
  for(GList *iter = dt_metadata_get_list(); iter; iter = iter->next)
  {
    const dt_metadata_t *md = (dt_metadata_t *)iter->data;
    if(!md->internal)
    {
      if(md->visible)
      {
        // caution: metadata is a simple list here
        metadata = g_list_prepend(metadata, g_strdup_printf("%u", md->key));
      }
    }
  }

  if(metadata)
  {
    metadata = g_list_reverse(metadata);  // list was built in reverse order, so un-reverse it
    GList *undo = NULL;
    if(undo_on) dt_undo_start_group(darktable.undo, DT_UNDO_METADATA);

    _metadata_execute(imgs, metadata, &undo, undo_on, DT_MA_REMOVE);

    if(undo_on)
    {
      dt_undo_record(darktable.undo, NULL, DT_UNDO_METADATA, undo, _pop_undo, _metadata_undo_data_free);
      dt_undo_end_group(darktable.undo);
    }

    g_list_free_full(metadata, g_free);
  }
}

void dt_metadata_set_list_id(const GList *img,
                             const GList *metadata,
                             const gboolean clear_on,
                             const gboolean undo_on)
{
  if(!g_list_is_empty(img))
  {
    GList *undo = NULL;
    if(undo_on) dt_undo_start_group(darktable.undo, DT_UNDO_METADATA);

    _metadata_execute(img, metadata, &undo, undo_on, clear_on ? DT_MA_SET : DT_MA_ADD);

    if(undo_on)
    {
      dt_undo_record(darktable.undo, NULL, DT_UNDO_METADATA, undo, _pop_undo, _metadata_undo_data_free);
      dt_undo_end_group(darktable.undo);
    }
  }
}

gboolean dt_metadata_already_imported(const char *filename, const char *datetime)
{
  if(!filename || !datetime)
    return FALSE;
  char *id = g_strconcat(filename, "-", datetime, NULL);
  sqlite3_stmt *stmt;
  DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
                              "SELECT COUNT(*) FROM main.meta_data WHERE value=?1",
                              -1, &stmt, NULL);
  DT_DEBUG_SQLITE3_BIND_TEXT(stmt, 1, id, -1, SQLITE_TRANSIENT);
  gboolean res = FALSE;
  if(sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_int(stmt, 0) != 0)
    res = TRUE;
  sqlite3_finalize(stmt);
  g_free(id);
  return res;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
