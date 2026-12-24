/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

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

#include "common/darktable.h"
#include "common/file_location.h"
#include "common/iptc_reference.h"

#include <glib-2.0/glib.h>
#include <json-glib/json-glib.h>
#include <limits.h>

static GHashTable *ipmd_tags_table = NULL;     // unprefixed tag name -> ipmdid
static GHashTable *ipmd_top_table = NULL;      // ipmdid -> dt_ipmd_data_t
static GHashTable *ipmd_struct_table = NULL;   // structure name -> GHashTable member id -> dt_ipmd_data_t

static void _free_ipmd_data(gpointer d)
{
  dt_ipmd_data_t *ipmd_data = (dt_ipmd_data_t *)d;

  g_free(ipmd_data->id);
  g_free(ipmd_data->name);
  g_free(ipmd_data->label);
  g_free(ipmd_data->helptext);
  g_free(ipmd_data->usernotes);
  g_free(ipmd_data->ipmdschema);
  g_free(ipmd_data->sortorder);
  g_free(ipmd_data->datatype);
  g_free(ipmd_data->dataformat);
  g_free(ipmd_data->propoccurrence);
  g_free(ipmd_data->isrequired);
  g_free(ipmd_data->xmpid);

  g_free(ipmd_data);
}

static void _free_hashtable(gpointer d)
{
  g_hash_table_destroy((GHashTable *)d);
}

static void _set_ipmd_data(const char *id, JsonObject *obj, dt_ipmd_data_t *ipmd_data)
{
  const char *ipmd_field_names[] = {
    "name", "label", "helptext", "usernotes", "ipmdschema", "sortorder",
    "datatype", "dataformat", "propoccurrence", "isrequired", "XMPid"
  };

  gchar **ipmd_field_ptrs[] = {
    &ipmd_data->name, &ipmd_data->label, &ipmd_data->helptext,
    &ipmd_data->usernotes, &ipmd_data->ipmdschema, &ipmd_data->sortorder,
    &ipmd_data->datatype, &ipmd_data->dataformat, &ipmd_data->propoccurrence,
    &ipmd_data->isrequired, &ipmd_data->xmpid
  };

  ipmd_data->id = g_strdup(id);

  for(int i = 0; i < G_N_ELEMENTS(ipmd_field_names); i++)
  {
    JsonNode *node = json_object_get_member(obj, ipmd_field_names[i]);
    if(node) *ipmd_field_ptrs[i] = json_node_dup_string(node);
  }
}

static GHashTable *_get_ipmd_table(JsonObject *start_obj, const gchar *identifier)
{
  GHashTable *table = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, _free_ipmd_data);

  JsonNode *top_node = json_object_get_member(start_obj, identifier);
  JsonObject *top_obj = json_node_get_object(top_node);
  GList *members = json_object_get_members(top_obj);

  for(GList *item = members; item; item = g_list_next(item))
  {
    const gchar *node_identifier = (gchar *)item->data;

    JsonNode *node = json_object_get_member(top_obj, node_identifier);
    JsonObject *obj = json_node_get_object(node);
    dt_ipmd_data_t *ipmd_data = g_malloc0(sizeof(dt_ipmd_data_t));
    _set_ipmd_data(node_identifier, obj, ipmd_data);
    g_hash_table_insert(table, g_strdup(node_identifier), ipmd_data);
  }
  g_list_free(members);

  return table;
}

// the tables below are process-global and parsed once; several threads
// (gui, metadata-locked callers) can reach the first use at the same time,
// so the load runs under a g_once
static GOnce _load_once = G_ONCE_INIT;

static gboolean _iptc_reference_load(void)
{
  if(ipmd_top_table) return TRUE;

  char datadir[PATH_MAX] = { 0 };
  dt_loc_get_datadir(datadir, sizeof(datadir));
  gchar *full_path = g_build_filename(datadir, "iptc-pmd-techreference_2025.1.json", NULL);

  if(!g_file_test(full_path, G_FILE_TEST_EXISTS))
  {
    dt_print(DT_DEBUG_ALWAYS, "[iptc reference] file not found: %s", full_path);
    g_free(full_path);
    return FALSE;
  }

  JsonParser *parser = json_parser_new();
  GError *error = NULL;

  if(!json_parser_load_from_file(parser, full_path, &error))
  {
    dt_print(DT_DEBUG_ALWAYS,
      "[iptc reference] failed to parse %s: %s",
      full_path, error ? error->message : "unknown error");
    if(error) g_error_free(error);
    g_object_unref(parser);
    g_free(full_path);
    return FALSE;
  }

  JsonNode *root = json_parser_get_root(parser);
  JsonObject *root_obj = json_node_get_object(root);

  // a file that parses but lacks the expected sections would leave the tables
  // empty; bail out so the reference resolves to nothing instead of to
  // half-built tables
  if(!root_obj
     || !json_object_get_member(root_obj, "et_topnoprefix")
     || !json_object_get_member(root_obj, "ipmd_top")
     || !json_object_get_member(root_obj, "ipmd_struct"))
  {
    dt_print(DT_DEBUG_ALWAYS, "[iptc reference] %s has an unexpected structure\n", full_path);
    g_object_unref(parser);
    g_free(full_path);
    return FALSE;
  }

  // all unprefixed tag names mapped to their ipmdid
  ipmd_tags_table = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  JsonNode *et_topnoprefix_node = json_object_get_member(root_obj, "et_topnoprefix");
  JsonObject *et_topnoprefix_obj = json_node_get_object(et_topnoprefix_node);
  GList *et_topnoprefix_members = json_object_get_members(et_topnoprefix_obj);

  for(GList *item = et_topnoprefix_members; item; item = g_list_next(item))
  {
    const gchar *tagname = (gchar *)item->data;

    JsonNode *tag_node = json_object_get_member(et_topnoprefix_obj, tagname);
    JsonObject *tag_obj = json_node_get_object(tag_node);
    JsonNode *ipmd_node = json_object_get_member(tag_obj, "ipmdid");
    if(!ipmd_node) continue;
    g_hash_table_insert(ipmd_tags_table, g_strdup(tagname), json_node_dup_string(ipmd_node));
  }
  g_list_free(et_topnoprefix_members);

  // all top level properties
  ipmd_top_table = _get_ipmd_table(root_obj, "ipmd_top");

  // all structure definitions, each a table of its members
  ipmd_struct_table = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, _free_hashtable);
  JsonNode *ipmd_struct_node = json_object_get_member(root_obj, "ipmd_struct");
  JsonObject *ipmd_struct_obj = json_node_get_object(ipmd_struct_node);
  GList *ipmd_struct_members = json_object_get_members(ipmd_struct_obj);

  for(GList *item = ipmd_struct_members; item; item = g_list_next(item))
  {
    const gchar *struct_name = (gchar *)item->data;

    JsonNode *struct_node = json_object_get_member(ipmd_struct_obj, struct_name);

    if(!JSON_NODE_HOLDS_OBJECT(struct_node)) continue;

    JsonObject *struct_obj = json_node_get_object(struct_node);
    GList *struct_members = json_object_get_members(struct_obj);
    GHashTable *struct_member_table = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, _free_ipmd_data);

    for(GList *struct_item = struct_members; struct_item; struct_item = g_list_next(struct_item))
    {
      const gchar *member_id = (gchar *)struct_item->data;

      JsonNode *member_node = json_object_get_member(struct_obj, member_id);

      if(!JSON_NODE_HOLDS_OBJECT(member_node)) continue;

      JsonObject *member_obj = json_node_get_object(member_node);
      dt_ipmd_data_t *ipmd_data = g_malloc0(sizeof(dt_ipmd_data_t));
      _set_ipmd_data(member_id, member_obj, ipmd_data);
      g_hash_table_insert(struct_member_table, g_strdup(member_id), ipmd_data);
    }
    g_list_free(struct_members);

    g_hash_table_insert(ipmd_struct_table, g_strdup(struct_name), struct_member_table);
  }
  g_list_free(ipmd_struct_members);

  g_object_unref(parser);
  g_free(full_path);

  return TRUE;
}

static gpointer _iptc_reference_load_once(gpointer data)
{
  _iptc_reference_load();
  return NULL;
}

gboolean dt_iptc_reference_ensure_loaded(void)
{
  // one attempt per process: a missing or malformed reference file is a
  // packaging fault, and retrying on every call would only spam the log
  g_once(&_load_once, _iptc_reference_load_once, NULL);
  return ipmd_top_table != NULL;
}

GHashTable *dt_iptc_reference_tops(void)
{
  return ipmd_top_table;
}

const dt_ipmd_data_t *dt_iptc_reference_top(const char *ipmdid)
{
  if(!ipmd_top_table || !ipmdid) return NULL;
  return g_hash_table_lookup(ipmd_top_table, ipmdid);
}

GHashTable *dt_iptc_reference_structures(void)
{
  return ipmd_struct_table;
}

GHashTable *dt_iptc_reference_struct(const char *struct_name)
{
  if(!ipmd_struct_table || !struct_name) return NULL;
  return g_hash_table_lookup(ipmd_struct_table, struct_name);
}

const char *dt_iptc_reference_ipmdid(const char *unprefixed_tagname)
{
  if(!ipmd_tags_table || !unprefixed_tagname) return NULL;
  return g_hash_table_lookup(ipmd_tags_table, unprefixed_tagname);
}

// strips a "prefix:" namespace qualification, returns the local name
static const char *_ipmd_local_name(const char *qualified)
{
  if(!qualified) return NULL;
  const char *colon = strrchr(qualified, ':');
  return colon ? colon + 1 : qualified;
}

gboolean dt_ipmd_tag_lookup(const char *tagname, dt_ipmd_tag_info_t *info)
{
  info->top = info->member = NULL;
  if(!ipmd_top_table || !tagname) return FALSE;

  // an exiv2 tagname is "family.namespace.property[.member],type";
  // only the property part (and member, if any) is of interest
  const char *t = strchr(tagname, '.');
  if(!t) return FALSE;
  t = strchr(t + 1, '.');
  if(!t) return FALSE;
  char *prop_and_type = g_strdup(t + 1);
  char *type = g_strrstr(prop_and_type, ",");
  if(type) *type = '\0';

  char *prop = prop_and_type;
  char *member = NULL;
  char *slash = strchr(prop, '/');
  if(slash)
  {
    *slash = '\0';
    member = slash + 1;
  }

  const char *prop_local = _ipmd_local_name(prop);

  if(member)
  {
    // a nested tag: "PropertyName/MemberName". the property part names the
    // top-level entry by its XMPid local name; the structure's members live
    // under the entry's dataformat, which need not equal the property name
    // (LocationCreated is the "Location" structure)
    const char *member_local = _ipmd_local_name(member);
    GHashTableIter iter;
    gpointer key = NULL, value = NULL;

    g_hash_table_iter_init(&iter, (GHashTable *)ipmd_top_table);
    while(g_hash_table_iter_next(&iter, &key, &value))
    {
      const dt_ipmd_data_t *top = (const dt_ipmd_data_t *)value;
      if(g_strcmp0(_ipmd_local_name(top->xmpid), prop_local) != 0) continue;
      info->top = top;
      break;
    }
    if(!info->top)
    {
      g_free(prop_and_type);
      return FALSE;
    }

    GHashTable *struct_table = (GHashTable *)g_hash_table_lookup(ipmd_struct_table, info->top->dataformat);
    if(struct_table) g_hash_table_iter_init(&iter, struct_table);

    while(struct_table && g_hash_table_iter_next(&iter, &key, &value))
    {
      const dt_ipmd_data_t *m = (const dt_ipmd_data_t *)value;
      if(g_strcmp0(_ipmd_local_name(m->xmpid), member_local) == 0)
      {
        info->member = m;
        break;
      }
    }
    if(!info->member)
    {
      g_free(prop_and_type);
      return FALSE;
    }
  }
  else
  {
    // a plain property: match by XMPid local name first, because the exiv2
    // property name need not equal the ExifTool prefix-less name the tag
    // table is keyed by (dc:creator is "creator" there, "Creator" here);
    // fall back to the ExifTool table
    GHashTableIter iter;
    gpointer key = NULL, value = NULL;

    g_hash_table_iter_init(&iter, (GHashTable *)ipmd_top_table);
    while(g_hash_table_iter_next(&iter, &key, &value))
    {
      const dt_ipmd_data_t *top = (const dt_ipmd_data_t *)value;
      if(g_strcmp0(_ipmd_local_name(top->xmpid), prop_local) == 0)
      {
        info->top = top;
        break;
      }
    }
    if(!info->top)
    {
      const char *ipmdid = g_hash_table_lookup(ipmd_tags_table, prop_local);
      if(ipmdid) info->top = dt_iptc_reference_top(ipmdid);
    }
  }

  g_free(prop_and_type);
  return info->top != NULL || info->member != NULL;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
