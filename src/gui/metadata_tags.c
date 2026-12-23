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

#include "common/exif.h"
#include "common/metadata.h"
#include "common/iptc_reference.h"
#include "gui/gtk.h"
#include "gui/metadata_tags.h"

typedef enum dt_metadata_tag_cols_t
{
  DT_METADATA_TAGS_COL_TAGNAME = 0,
  DT_METADATA_TAGS_COL_DISPLAY,
  DT_METADATA_TAGS_COL_TYPE,
  DT_METADATA_TAGS_COL_LOWER,  // lowercased display, used for filtering
  DT_METADATA_TAGS_NUM_COLS
} dt_metadata_tag_cols_t;

static GtkTreeStore *store;
static GtkTreeModelFilter *filter;
static GtkWidget *sel_entry;
static gchar *filter_text;
static GtkTreeView *sel_view;
static GList *taglist = NULL;
static GtkWidget *add_button;

void dt_metadata_tag_free(gpointer data)
{
  dt_metadata_tag_t *tag = (dt_metadata_tag_t *)data;

  g_free(tag->tagname);
  g_free(tag->name);
  g_free(tag);
}

GList *dt_metadata_tag_list_free(GList *list)
{
  g_list_free_full(list, dt_metadata_tag_free);
  return NULL;
}

// the display name a tag is added with: the one the IPTC reference suggests,
// falling back to the tag's own name, then the tagname itself
static gchar *_tag_name(const char *tagname)
{
  dt_ipmd_tag_info_t info;
  gchar *subkey = g_strdup(dt_metadata_get_tag_subkey(tagname));

  if(!dt_ipmd_tag_lookup(tagname, &info))
    return subkey ? subkey : g_strdup(tagname);

  if(info.member && info.top)
  {
    // qualify with the XMPid local name, not the dataformat: the display
    // names are unique-constrained in the database, and several tops share
    // one dataformat (LocationCreated and LocationShown are both "Location")
    const char *qual = info.top->xmpid;
    const char *colon = qual ? strrchr(qual, ':') : NULL;
    qual = colon ? colon + 1 : qual;
    if(!qual || !*qual) qual = info.top->dataformat;
    if(!qual) qual = info.top->id;
    if(qual)
    {
      gchar *name = g_strdup_printf("%s.%s", qual, info.member->id);
      g_free(subkey);
      return name;
    }
  }

  if(info.top && info.top->name)
  {
    gchar *name = g_strdup(info.top->name);
    g_free(subkey);
    return name;
  }

  return subkey ? subkey : g_strdup(tagname);
}

static dt_metadata_tag_t *_tag_item(const char *tagname)
{
  dt_metadata_tag_t *item = g_malloc0(sizeof(*item));
  item->tagname = g_strdup(tagname);
  item->name = _tag_name(tagname);
  return item;
}

static gboolean _row_matches(const char *lower)
{
  // an empty filter shows everything; the static filter_text is NULL until the entry fires "changed"
  if(!filter_text || !*filter_text) return TRUE;
  if(!lower) return TRUE;
  return g_strrstr(lower, filter_text) != NULL;
}

// the filter also matches on the struct parent, so that filtering on the
// struct name reveals all of its members, and a parent stays visible while
// any of its members matches
static gboolean _filter_visible(GtkTreeModel *model, GtkTreeIter *iter, gpointer user_data)
{
  gchar *lower = NULL;
  gtk_tree_model_get(model, iter, DT_METADATA_TAGS_COL_LOWER, &lower, -1);

  gboolean visible = _row_matches(lower);
  g_free(lower);

  if(visible) return TRUE;

  // a struct row stays visible while any of its members matches. only the row's
  // own children are inspected (no path arithmetic: path_up/get_iter assert on
  // top-level rows); a plain tag has no children, so the loop never runs
  GtkTreeIter child;
  if(gtk_tree_model_iter_children(model, &child, iter))
  {
    do
    {
      gchar *child_lower = NULL;
      gtk_tree_model_get(model, &child, DT_METADATA_TAGS_COL_LOWER, &child_lower, -1);
      visible = _row_matches(child_lower);
      g_free(child_lower);
    }
    while(!visible && gtk_tree_model_iter_next(model, &child));
  }

  return visible;
}

static void _tag_name_changed(GtkEntry *entry, gpointer user_data)
{
  // the entry owns its buffer, so we only read it; g_utf8_strdown returns a fresh copy
  const gchar *text = gtk_entry_get_text(GTK_ENTRY(sel_entry));
  g_free(filter_text);
  filter_text = g_utf8_strdown(text, -1);

  if(filter) gtk_tree_model_filter_refilter(filter);
}

GList *dt_metadata_tags_get_selected()
{
  GtkTreeSelection *selection = gtk_tree_view_get_selection(sel_view);
  GtkTreeIter iter;
  if(!gtk_tree_selection_get_selected(selection, NULL, &iter)) return NULL;

  // read the selection straight from the filter (the view's own model); a plain
  // tag contributes itself, a struct contributes the member rows visible under
  // it. (convert_child_iter_to_iter is unreliable here, so we never map the
  // filter's iter back into the store)
  gchar *tagname = NULL;
  gtk_tree_model_get(GTK_TREE_MODEL(filter), &iter, DT_METADATA_TAGS_COL_TAGNAME, &tagname, -1);

  GList *result = NULL;
  if(gtk_tree_model_iter_has_child(GTK_TREE_MODEL(filter), &iter))
  {
    GtkTreeIter child;
    if(gtk_tree_model_iter_children(GTK_TREE_MODEL(filter), &child, &iter))
    {
      do
      {
        gchar *ct = NULL;
        gtk_tree_model_get(GTK_TREE_MODEL(filter), &child, DT_METADATA_TAGS_COL_TAGNAME, &ct, -1);
        if(ct) result = g_list_prepend(result, _tag_item(ct));
        g_free(ct);
      } while(gtk_tree_model_iter_next(GTK_TREE_MODEL(filter), &child));
    }
    result = g_list_reverse(result);
  }
  else if(tagname)
  {
    result = g_list_prepend(result, _tag_item(tagname));
  }

  g_free(tagname);
  return result;
}

static void _tree_selection_change(GtkTreeSelection *selection, gpointer user_data)
{
  const int nb = gtk_tree_selection_count_selected_rows(selection);
  gtk_widget_set_sensitive(add_button, nb > 0);
}

// the row of a struct, created on first use; NULL if the tag is no struct.
// the parent is addressed by GtkTreePath, not by a copied GtkTreeIter: a
// copied iter goes stale as soon as the store reallocates, the path does not
static GtkTreePath *_struct_parent(const char *struct_name, const char *display, const char *tagname,
                                   GHashTable *parents)
{
  if(!struct_name) return NULL;

  GtkTreePath *path = g_hash_table_lookup(parents, struct_name);
  if(path) return path;

  gchar *lower = g_utf8_strdown(display, -1);
  GtkTreeIter iter;
  gtk_tree_store_insert_with_values(store, &iter, NULL, -1,
                     DT_METADATA_TAGS_COL_TAGNAME, tagname,
                     DT_METADATA_TAGS_COL_DISPLAY, display,
                     DT_METADATA_TAGS_COL_TYPE, NULL,
                     DT_METADATA_TAGS_COL_LOWER, lower,
                     -1);
  g_free(lower);
  path = gtk_tree_model_get_path(GTK_TREE_MODEL(store), &iter);
  g_hash_table_insert(parents, g_strdup(struct_name), path);
  return path;
}

static void _insert_tag_row(const char *tagname, GHashTable *parents)
{
  char *type = g_strdup(tagname);
  char *t = g_strstr_len(type, -1, ",");
  if(t)
  {
    *t = '\0';
    t++;
  }

  // both the display and the tag key darktable saves with are the tagname
  // minus the exiv2 type suffix (the type is looked up separately and shown in
  // its own column)
  const char *display = type;
  gchar *lower = g_utf8_strdown(display, -1);

  dt_ipmd_tag_info_t info;
  if(dt_ipmd_tag_lookup(tagname, &info) && info.member && info.top)
  {
    // a struct member, grouped under its struct. the group key is the top
    // identifier, not the dataformat: LocationCreated and LocationShown share
    // the "Location" dataformat but are distinct groups
    GtkTreePath *parent_path = _struct_parent(info.top->id, info.top->name, tagname, parents);
    GtkTreeIter parent_iter, *parent = NULL;
    if(parent_path && gtk_tree_model_get_iter(GTK_TREE_MODEL(store), &parent_iter, parent_path)) parent = &parent_iter;
    gtk_tree_store_insert_with_values(store, NULL, parent, -1,
                       DT_METADATA_TAGS_COL_TAGNAME, display,
                       DT_METADATA_TAGS_COL_DISPLAY, display,
                       DT_METADATA_TAGS_COL_TYPE, t ? t : "XmpText",
                       DT_METADATA_TAGS_COL_LOWER, lower,
                       -1);
  }
  else
  {
    gtk_tree_store_insert_with_values(store, NULL, NULL, -1,
                       DT_METADATA_TAGS_COL_TAGNAME, display,
                       DT_METADATA_TAGS_COL_DISPLAY, display,
                       DT_METADATA_TAGS_COL_TYPE, t ? t : "XmpText",
                       DT_METADATA_TAGS_COL_LOWER, lower,
                       -1);
  }

  g_free(lower);
  g_free(type);
}

GtkWidget *dt_metadata_tags_dialog(GtkWidget *parent,
                                   gpointer metadata_activated_callback,
                                   gpointer user_data)
{
  GtkWidget *dialog = gtk_dialog_new_with_buttons(_("select tag"), GTK_WINDOW(parent),
                                                  GTK_DIALOG_DESTROY_WITH_PARENT,
                                                  _("_add"), GTK_RESPONSE_ACCEPT,
                                                  _("_done"), GTK_RESPONSE_NONE, NULL);
  gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_NONE);
  // "_add" was modal via the gtk_dialog_run() loop; keep it modal now
  gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);
  gtk_window_set_default_size(GTK_WINDOW(dialog), DT_PIXEL_APPLY_DPI(500), DT_PIXEL_APPLY_DPI(300));
  gtk_window_set_position(GTK_WINDOW(dialog), GTK_WIN_POS_CENTER_ON_PARENT);

  // keep a reference to the "add" button to toggle its sensitivity
  add_button = gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);

  sel_entry = gtk_entry_new();
  gtk_entry_set_text(GTK_ENTRY(sel_entry), "");
  gtk_widget_set_tooltip_text(sel_entry, _("list filter"));
  gtk_entry_set_activates_default(GTK_ENTRY(sel_entry), TRUE);
  g_signal_connect(G_OBJECT(sel_entry), "changed", G_CALLBACK(_tag_name_changed), NULL);

  store = gtk_tree_store_new(DT_METADATA_TAGS_NUM_COLS, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
  filter = GTK_TREE_MODEL_FILTER(gtk_tree_model_filter_new(GTK_TREE_MODEL(store), NULL));
  gtk_tree_model_filter_set_visible_func(GTK_TREE_MODEL_FILTER(filter), _filter_visible, NULL, NULL);

  // the reference file is optional; without it the list is plain tag names
  dt_iptc_reference_ensure_loaded();

  // the structure rows the reference entries get grouped under; the values
  // are GtkTreePaths owned by the table
  GHashTable *parents = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)gtk_tree_path_free);

  if(!taglist)
    taglist = (GList *) dt_exif_get_exiv2_taglist();

  // the tags darktable itself provides, not in the exiv2 list
  const char *darktable_tags[] =
  {
    "Xmp.darktable.version_name",
    "Xmp.xmpMM.PreservedFileName"
  };

  for(GList *tag = taglist; tag; tag = g_list_next(tag))
    _insert_tag_row(tag->data, parents);

  for(size_t i = 0; i < G_N_ELEMENTS(darktable_tags); i++)
    _insert_tag_row(darktable_tags[i], parents);

  g_hash_table_destroy(parents);

  gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(store), DT_METADATA_TAGS_COL_DISPLAY, GTK_SORT_ASCENDING);

  sel_view = GTK_TREE_VIEW(gtk_tree_view_new());
  GtkWidget *w = dt_gui_scroll_wrap(GTK_WIDGET(sel_view));
  gtk_widget_set_tooltip_text(GTK_WIDGET(sel_view), _("list of available tags. click 'add' button or double-click on tag to add the selected one"));
  GtkTreeSelection *selection = gtk_tree_view_get_selection(sel_view);
  gtk_tree_selection_set_mode(selection, GTK_SELECTION_SINGLE);
  g_signal_connect(selection, "changed", G_CALLBACK(_tree_selection_change), NULL);
  GtkCellRenderer *renderer = gtk_cell_renderer_text_new();
  GtkTreeViewColumn *col = gtk_tree_view_column_new_with_attributes(_("tag"), renderer, "text", DT_METADATA_TAGS_COL_DISPLAY, NULL);
  gtk_tree_view_column_set_expand(col, TRUE);
  gtk_tree_view_append_column(sel_view, col);
  renderer = gtk_cell_renderer_text_new();
  col = gtk_tree_view_column_new_with_attributes(_("type"), renderer, "text", DT_METADATA_TAGS_COL_TYPE, NULL);
  gtk_tree_view_append_column(sel_view, col);
  gtk_tree_view_set_model(sel_view, GTK_TREE_MODEL(filter));
  g_object_unref(filter);
  g_signal_connect(G_OBJECT(sel_view), "row-activated", G_CALLBACK(metadata_activated_callback), user_data);

  dt_gui_dialog_add(GTK_DIALOG(dialog), sel_entry, w);
  return dialog;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
