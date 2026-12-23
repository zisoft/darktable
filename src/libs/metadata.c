/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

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
#include "bauhaus/bauhaus.h"
#include "common/metadata.h"
#include "common/iptc_reference.h"
#include "common/collection.h"
#include "common/darktable.h"
#include "common/debug.h"
#include "control/signal.h"
#include "dtgtk/button.h"
#include "gui/accelerators.h"
#include "gui/gtk.h"
#include "gui/gtkentry.h"
#include "gui/metadata_tags.h"
#include "libs/lib.h"
#include "libs/lib_api.h"
#ifdef GDK_WINDOWING_QUARTZ
#include "osx/osx.h"
#endif
#include <gdk/gdkkeysyms.h>

DT_MODULE(5)

typedef enum dt_metadata_pref_cols_t
{
  DT_METADATA_PREF_COL_KEY,         // key
  DT_METADATA_PREF_COL_TAGNAME,     // xmp tag name
  DT_METADATA_PREF_COL_NAME,        // displayed name
  DT_METADATA_PREF_COL_VISIBLE,     // visibility
  DT_METADATA_PREF_COL_PRIVATE,     // do not export
  DT_METADATA_PREF_NUM_COLS
} dt_metadata_pref_cols_t;

typedef struct dt_lib_metadata_t
{
  GHashTable *metadata_texts;
  GHashTable *metadata_counts;
  GtkWidget *grid, *button_box, *apply_button, *cancel_button, *delete_button;
  GtkWidget *dialog;
  GtkListStore *liststore;
  GtkTreeView *tree_view;
  GList *last_act_on;
  GList *setting_names;
  GList *metadata_to_delete;
  int num_grid_rows;
  int act_on_count;
  int add_counter;
  gboolean needs_rebuild;
} dt_lib_metadata_t;

static void _write_metadata(dt_lib_module_t *self);
static void _rebuild_rows(dt_lib_module_t *self);
static void _plain_remove_clicked(GtkButton *button, dt_lib_module_t *self);
static void _plain_add_clicked(GtkButton *button, dt_lib_module_t *self);
static int _struct_header_row(dt_lib_metadata_t *d, const char *header_name,
                              const char *family, int row, GList *members,
                              int instance, gboolean can_remove,
                              dt_lib_module_t *self);
static void _emit_metadata_rows(dt_lib_module_t *self);
static void _fill_one_textview(GtkTextView *textview,
                               const int count,
                               const char *text,
                               const gboolean has_value);
static GtkTextView *_add_grid_row(dt_metadata_t *metadata, int row,
                                  const int occurrence, dt_lib_module_t *self);

const char *name(dt_lib_module_t *self)
{
  return _("metadata editor");
}

const char *description(dt_lib_module_t *self)
{
  return _("modify text metadata fields of\n"
           "the currently selected images");
}

dt_view_type_flags_t views(dt_lib_module_t *self)
{
  return DT_VIEW_LIGHTTABLE | DT_VIEW_TETHERING;
}

uint32_t container(dt_lib_module_t *self)
{
  return DT_UI_CONTAINER_PANEL_RIGHT_CENTER;
}

static gchar *_get_buffer_text(GtkTextView *textview)
{
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(textview);
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(buffer, &start, &end);
  return gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
}

static gboolean _is_leave_unchanged(GtkTextView *textview)
{
  return GPOINTER_TO_INT(g_object_get_data(G_OBJECT(textview), "tv_multiple"));
}

static gboolean _set_leave_unchanged(GtkTextView *textview, GtkWidget *label)
{
  gchar *text = _get_buffer_text(textview);
  const gchar *text_orig = (gchar *)g_object_get_data(G_OBJECT(textview), "text_orig");
  const gboolean leave_unchanged = _is_leave_unchanged(textview);
  const gboolean this_changed = text_orig && !leave_unchanged
                              ? strcmp(text, text_orig)
                              : text[0] != 0;
  g_free(text);

  gtk_widget_set_name(label, this_changed ? "dt-metadata-changed" : NULL);

  gtk_container_foreach(GTK_CONTAINER(textview),
                        (GtkCallback)gtk_widget_set_visible,
                        GINT_TO_POINTER(leave_unchanged && !this_changed));
  return this_changed;
}

static GtkLabel *_get_label_from_grid_at_row(const uint32_t row, dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;

  GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 0, row);
  if(!cell) return NULL;
  GtkLabel *label = g_object_get_data(G_OBJECT(cell), "label");
  return label;
}

static GtkTextView *_get_textview_from_grid_at_row(const uint32_t row, dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;

  GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, row);
  if(!cell) return NULL;
  GtkTextView *textview = g_object_get_data(G_OBJECT(cell), "textview");
  return textview;
}

// the apply button follows two kinds of edit: text that differs from what is
// stored, and rows marked for removal. only the first emits a buffer change,
// so removals have to refresh the button themselves
static void _update_apply_button(dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;
  DT_GUARD_GUI_UPDATE();

  gboolean changed = FALSE;
  for(unsigned int row = 0; row < d->num_grid_rows; row++)
  {
    GtkLabel *label = _get_label_from_grid_at_row(row, self);
    GtkTextView *textview = _get_textview_from_grid_at_row(row, self);

    if(label)
      changed |= _set_leave_unchanged(textview, GTK_WIDGET(label))
               | (g_object_get_data(G_OBJECT(textview), "row_value") != NULL
                  && GPOINTER_TO_INT(g_object_get_data(G_OBJECT(textview), "row_removed")));
  }

  gtk_widget_set_sensitive(d->button_box, changed);
}

static void _textbuffer_changed(GtkTextBuffer *buffer, dt_lib_module_t *self)
{
  _update_apply_button(self);
}

static GtkTextView *_get_textview_by_key(const uint32_t key,
                                         dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = self->data;

  // find textview by metadata key
  for(int row = 0; row < d->num_grid_rows; row++)
  {
    GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, row);
    if(!cell) continue;
    // cells without a "key" (struct header rows park their buttons in this
    // column) would read as key 0 and swallow the lookup of that key
    const gpointer keydata = g_object_get_data(G_OBJECT(cell), "key");
    if(!keydata) continue;
    const uint32_t metadata_key = GPOINTER_TO_UINT(keydata);
    if(metadata_key == key)
    {
      GtkTextView *textview = g_object_get_data(G_OBJECT(cell), "textview");
      return textview;
    }
  }

  return NULL;
}

// one grid row's worth of state: the stored value the row represents (NULL
// when the row has none), so the write path can tell an untouched row from
// an edited one without consulting the database again
typedef struct
{
  char *tagname;
  char *text;
  char *row_value;
  gboolean removed;
} dt_lib_metadata_row_t;

// removes one value row: a row that was added and never filled in disappears
// at once, a stored one is marked so the writer drops it on apply. shared by
// the retired per-row buttons and the struct group headers
static void _remove_value_row(GtkTextView *tv, dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;

  if(!g_object_get_data(G_OBJECT(tv), "row_value"))
  {
    // a row that was added and never filled in: take it away right away
    for(unsigned int row = 0; row < d->num_grid_rows; row++)
    {
      GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, row);
      if(!cell) continue;
      if(g_object_get_data(G_OBJECT(cell), "textview") == tv)
      {
        gtk_grid_remove_row(GTK_GRID(d->grid), row);
        d->num_grid_rows--;
        break;
      }
    }
    return;
  }

  g_object_set_data(G_OBJECT(tv), "row_removed", GINT_TO_POINTER(TRUE));
  gtk_widget_set_sensitive(GTK_WIDGET(tv), FALSE);
  GtkWidget *label = g_object_get_data(G_OBJECT(tv), "label_widget");
  if(label) gtk_widget_set_opacity(label, 0.5);
  // marking does not touch any buffer, so recompute the apply button here
  _textbuffer_changed(NULL, self);
}

static void _fill_one_textview(GtkTextView *textview,
                               const int count,
                               const char *text,
                               const gboolean has_value)
{
  g_object_set_data(G_OBJECT(textview), "tv_multiple", GINT_TO_POINTER(count == 1));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(textview);

  if(count <= 1 || !has_value)
  {
    gtk_text_buffer_set_text(buffer, "", -1);
    g_object_set_data_full(G_OBJECT(textview), "row_value", NULL, g_free);
  }
  else
  {
    gtk_text_buffer_set_text(buffer, text, -1);
    g_object_set_data_full(G_OBJECT(textview), "row_value", g_strdup(text), g_free);
    // replacing a qdata with a destroy notify frees the old value, so no
    // manual g_free here or the notify double-frees
    g_object_set_data_full(G_OBJECT(textview), "text_orig", g_strdup(text), g_free);
  }
}


static void _free_list_entry(gpointer key, gpointer value, gpointer user_data)
{
  g_list_free_full((GList *)value, g_free);

  if(user_data)
  {
    dt_lib_metadata_t *d = (dt_lib_metadata_t *)user_data;
    g_hash_table_replace(d->metadata_texts,
                         key,
                         NULL);
  }
}

static void _reset_count_entry(gpointer key, gpointer value, gpointer user_data)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)user_data;
  g_hash_table_replace(d->metadata_counts, key, GINT_TO_POINTER(0));
}

void gui_update(dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = self->data;

  GList *imgs = dt_act_on_get_images(FALSE, FALSE, FALSE);

  // first we want to make sure the list of images to act on has changed
  // this is not the case if mouse hover change but still stay in selection for ex.
  if(imgs && d->last_act_on && dt_list_length_equal(imgs, d->last_act_on))
  {
    gboolean changed = FALSE;
    GList *l = d->last_act_on;
    GList *ll = (GList *)imgs;
    while(l && ll)
    {
      if(GPOINTER_TO_INT(l->data) != GPOINTER_TO_INT(ll->data))
      {
        changed = TRUE;
        break;
      }
      l = g_list_next(l);
      ll = g_list_next(ll);
    }
    if(!changed)
    {
      g_list_free(imgs);
      return;
    }
  }

  _write_metadata(self);
  d->last_act_on = imgs;

  // using dt_metadata_get() is not possible here. we want to do all
  // this in a single pass, everything else takes ages.
  gchar *images = dt_act_on_get_query(FALSE);
  const uint32_t imgs_count = g_list_length((GList *)imgs);
  d->act_on_count = (int)imgs_count;

  g_hash_table_foreach(d->metadata_texts, _free_list_entry, d);
  g_hash_table_foreach(d->metadata_counts, _reset_count_entry, d);

  if(images)
  {
    GList *counts = dt_metadata_get_counts(images);
    g_free(images);

    for(GList *iter = counts; iter; iter = iter->next)
    {
      const dt_metadata_count_t *c = iter->data;

      GList *texts = g_hash_table_lookup(d->metadata_texts, GINT_TO_POINTER(c->key));
      // append, not prepend: the query orders values by first insertion, and
      // that is the order the xmp writer pairs Bag items in. the query groups
      // by value, so a value stored more than once arrives with a count and
      // has to arrive that many times or the instance rows misalign
      for(int rep = 0; rep < c->count; rep++)
        texts = g_list_append(texts, g_strdup(c->value));
      g_hash_table_replace(d->metadata_texts,
                           GINT_TO_POINTER(c->key),
                           texts);
      g_hash_table_replace(d->metadata_counts,
                           GINT_TO_POINTER(c->key),
                           GINT_TO_POINTER((c->count >= imgs_count) ? 2 : 1));
    }
    g_list_free_full(counts, dt_metadata_count_free);
  }

  DT_ENTER_GUI_UPDATE();
  _rebuild_rows(self);
  DT_LEAVE_GUI_UPDATE();

  _textbuffer_changed(NULL, self);
  gtk_widget_set_sensitive(d->grid, imgs_count > 0);
}

static void _image_selection_changed_callback(gpointer instance,
                                              dt_lib_module_t *self)
{
  dt_lib_gui_queue_update(self);
}

// undo and imports change the database behind the panel's back; without a
// listener the grid keeps showing pre-undo values until the selection
// changes. unsaved edits must survive, so the refetch is forced only while
// every row still matches its stored value
static void _metadata_changed_callback(gpointer instance,
                                       const int type,
                                       dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;

  gboolean dirty = FALSE;
  for(unsigned int row = 0; row < d->num_grid_rows && !dirty; row++)
  {
    GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, row);
    if(!cell) continue;
    GtkTextView *textview = g_object_get_data(G_OBJECT(cell), "textview");
    if(!textview) continue;

    gchar *text = _get_buffer_text(textview);
    const gchar *text_orig = g_object_get_data(G_OBJECT(textview), "text_orig");
    const gboolean differs = text_orig && !_is_leave_unchanged(GTK_TEXT_VIEW(textview))
                           ? strcmp(text, text_orig)
                           : text[0] != 0;
    g_free(text);
    dirty = differs;
  }
  if(dirty) return;

  g_list_free(d->last_act_on);
  d->last_act_on = NULL;
  dt_lib_gui_queue_update(self);
}

static void _collection_updated_callback(gpointer instance,
                                         const dt_collection_change_t query_change,
                                         const dt_collection_properties_t changed_property,
                                         gpointer imgs,
                                         const int next,
                                         dt_lib_module_t *self)
{
  dt_lib_gui_queue_update(self);
}

static void _append_kv(GList **l,
                       const gchar *key,
                       const gchar *value)
{
  *l = g_list_append(*l, (gchar *)key);
  *l = g_list_append(*l, (gchar *)value);
}

static void _write_metadata(dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = self->data;

  // collect the rows once: the write path replaces a key's values wholesale,
  // so keys no row touched stay out, and keys a row touched must send every
  // surviving row - the untouched ones carry the siblings that would
  // otherwise be dropped
  GList *rows = NULL;
  for(unsigned int i = 0; i < d->num_grid_rows; i++)
  {
    GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, i);
    if(!cell) continue;
    GtkTextView *textview = g_object_get_data(G_OBJECT(cell), "textview");
    if(!textview) continue;

    dt_lib_metadata_row_t *r = g_malloc0(sizeof(dt_lib_metadata_row_t));
    r->tagname = g_object_get_data(G_OBJECT(textview), "tagname");
    r->text = _get_buffer_text(textview);
    r->row_value = g_object_get_data(G_OBJECT(textview), "row_value");
    r->removed = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(textview), "row_removed"));
    rows = g_list_append(rows, r);
  }

  GHashTable *active = g_hash_table_new(g_str_hash, g_str_equal);
  for(GList *it = rows; it; it = it->next)
  {
    const dt_lib_metadata_row_t *r = it->data;
    const gboolean changed = r->removed
                           ? r->row_value != NULL
                           : (r->row_value ? strcmp(r->text, r->row_value)
                                           : r->text[0] != 0);
    if(changed)
      g_hash_table_add(active, (gpointer)r->tagname);
  }

  GList *key_value = NULL;
  for(GList *it = rows; it; it = it->next)
  {
    const dt_lib_metadata_row_t *r = it->data;
    if(r->removed) continue;
    if(!g_hash_table_contains(active, r->tagname)) continue;
    // an empty row that was never filled in adds nothing
    if(!r->row_value && !r->text[0]) continue;
    _append_kv(&key_value, r->tagname, g_strdup(r->text));
  }

  // a key whose every row was removed gets no pair from the loop above;
  // set_list replaces a key's values only when the key appears at all, so
  // send one empty value to wipe its stored ones
  const GList *akeys = g_hash_table_get_keys(active);
  for(const GList *ak = akeys; ak; ak = ak->next)
  {
    gboolean present = FALSE;
    for(GList *it = key_value; it && it->next; it = it->next->next)
      if(!g_strcmp0((const gchar *)it->data, (const gchar *)ak->data))
      {
        present = TRUE;
        break;
      }
    // the cleanup below frees every value node, so the empty value has to
    // be heap-allocated like the others, not a string literal
    if(!present) _append_kv(&key_value, (const gchar *)ak->data, g_strdup(""));
  }
  g_hash_table_unref(active);
  for(GList *it = rows; it; it = it->next)
  {
    dt_lib_metadata_row_t *r = it->data;
    g_free(r->text);
    g_free(r);
  }
  g_list_free(rows);

  // the metadata-changed signal below is raised synchronously and the panel's
  // own handler frees d->last_act_on when every row looks clean, so the ids
  // are copied here and the copy handed to set_list and the synch alike
  GList *act_on = NULL;
  if(key_value && d->last_act_on)
    for(GList *i = d->last_act_on; i; i = i->next)
      act_on = g_list_append(act_on, i->data);
  if(act_on)
  {
    dt_gui_cursor_set_busy();
    dt_metadata_set_list(act_on, key_value, TRUE);

    // NOTE: we free only one item out of two
    for(GList *l = key_value; l; l = l->next->next)
      g_free(l->next->data);
    g_list_free(key_value);

    DT_CONTROL_SIGNAL_RAISE(DT_SIGNAL_MOUSE_OVER_IMAGE_CHANGE);
    DT_CONTROL_SIGNAL_RAISE(DT_SIGNAL_METADATA_CHANGED, DT_METADATA_SIGNAL_NEW_VALUE);

    dt_image_synch_xmps(act_on);
    dt_gui_cursor_clear_busy();
    g_list_free(act_on);
  }

  g_list_free(d->last_act_on);
  d->last_act_on = NULL;

  dt_lib_gui_queue_update(self);
}

static void _apply_button_clicked(GtkButton *button,
                                  dt_lib_module_t *self)
{
  _write_metadata(self);

  gtk_window_set_focus(GTK_WINDOW(dt_ui_main_window(darktable.gui->ui)), NULL);
}

static void _cancel_button_clicked(GtkButton *button,
                                   dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = self->data;
  g_list_free(d->last_act_on);
  d->last_act_on = NULL;

  dt_lib_gui_queue_update(self);
  gtk_window_set_focus(GTK_WINDOW(dt_ui_main_window(darktable.gui->ui)), NULL);
}

static gboolean _textview_focus(GtkWidget *widget,
                                GtkDirectionType d,
                                gpointer user_data);

static gboolean _key_pressed_cb(GtkEventControllerKey *controller,
                                   guint keyval,
                                   guint keycode,
                                   GdkModifierType state,
                                   dt_lib_module_t *self)
{
  GtkWidget *textview = dt_gui_get_widget(controller);
  dt_lib_metadata_t *d = self->data;

  switch(keyval)
  {
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
      if(!dt_modifier_is(state, GDK_CONTROL_MASK))
      {
        gtk_button_clicked(GTK_BUTTON(d->apply_button));
        return TRUE;
      }
      break;
    case GDK_KEY_Escape:
      if(dt_modifier_is(state, 0))
      {
        gtk_button_clicked(GTK_BUTTON(d->cancel_button));
        return TRUE;
      }
      break;
    case GDK_KEY_Tab:
    case GDK_KEY_ISO_Left_Tab:
      // consume tab here: a move-focus handler returning TRUE stops the
      // signal but not the window's own focus navigation, which then moved
      // focus a second time per press and skipped every other entry
      if(_textview_focus(textview,
                         keyval == GDK_KEY_ISO_Left_Tab
                             || (keyval == GDK_KEY_Tab
                                 && dt_modifier_is(state, GDK_SHIFT_MASK))
                             ? GTK_DIR_TAB_BACKWARD
                             : GTK_DIR_TAB_FORWARD,
                         self))
        return TRUE;
      break;
    default:
      break;
  }

  GdkEvent *event = dt_gui_get_current_event(GTK_EVENT_CONTROLLER(controller));
#if GTK_CHECK_VERSION(4, 0, 0)
  /* GTK4: GtkTextView's internal key controller does the IM filtering
   * itself; gtk_text_view_im_context_filter_keypress() is gone.  Let
   * the event propagate so the textview handles it natively. */
  (void)event;
  return FALSE;
#else
  const gboolean handled =
    gtk_text_view_im_context_filter_keypress(GTK_TEXT_VIEW(textview), (GdkEventKey *)event);
  gdk_event_free(event);
  return handled;
#endif
}

static void _update_layout(dt_lib_module_t *self);

static gboolean _textview_focus(GtkWidget *widget,
                                GtkDirectionType d,
                                gpointer user_data)
{
  // rebuild the chain on every tab: a definition can be hidden or rows
  // added since the last pass, and a stale chain links rows that are no
  // longer focusable, grabbing an invisible widget instead
  _update_layout(user_data);
  GtkWidget *target = g_object_get_data
    (G_OBJECT(widget),
     d == GTK_DIR_TAB_FORWARD ? "meta_next" : "meta_prev");
  // rows without a chain entry (added moments ago, or a layout pass still
  // due) fall through to GTK's own tab navigation instead of grabbing NULL
  if(!GTK_IS_WIDGET(target)) return FALSE;
  gtk_widget_grab_focus(target);
  return TRUE;
}

int position(const dt_lib_module_t *self)
{
  return 510;
}

static void _update_layout(dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = self->data;

  dt_pthread_mutex_lock(&darktable.metadata_threadsafe);
  for(GList *iter = dt_metadata_get_list(); iter; iter = iter->next)
  {
    dt_metadata_t *metadata = (dt_metadata_t *)iter->data;

    const gboolean visible = !metadata->internal && metadata->visible;

    int row = 0;
    while(row < d->num_grid_rows)
    {
      GtkWidget *lb_cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 0, row);
      GtkWidget *tv_cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, row);
      // header rows park their buttons in the entry column; only a cell
      // carrying a real textview participates in visibility and the tab
      // chain, or the buttons masquerade as entry zero and a NULL
      // textview enters the chain
      GtkWidget *current = tv_cell
        ? g_object_get_data(G_OBJECT(tv_cell), "textview")
        : NULL;
      if(!current)
      {
        row++;
        continue;
      }
      const uint32_t key = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tv_cell), "key"));

      if(key == metadata->key)
      {
        // no_show_all so a later show_all() pass (the grid toggles that
        // flag around rebuilds) does not resurrect rows the definition
        // hides
        gtk_widget_set_no_show_all(lb_cell, !visible);
        gtk_widget_set_no_show_all(tv_cell, !visible);
        gtk_widget_set_visible(lb_cell, visible);
        gtk_widget_set_visible(tv_cell, visible);

        GtkWidget *label = g_object_get_data(G_OBJECT(lb_cell), "label");
        gtk_label_set_label(GTK_LABEL(label), metadata->name);

        if(visible) _set_leave_unchanged(GTK_TEXT_VIEW(current), label);
        break;
      }
      row++;
    }
  }
  dt_pthread_mutex_unlock(&darktable.metadata_threadsafe);

  // tab chain over every visible entry cell in grid order: the instance
  // rows of a family and rows added at runtime chain like any other entry,
  // which the old per-definition chaining left out and tabbing into them
  // then grabbed focus of a NULL widget
  GtkWidget *first = NULL, *previous = NULL;
  for(int row = 0; row < d->num_grid_rows; row++)
  {
    GtkWidget *tv_cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, row);
    GtkWidget *current = tv_cell
        ? g_object_get_data(G_OBJECT(tv_cell), "textview")
        : NULL;
    // test the cell, not the textview: hiding a definition hides the
    // scrolled window, and a child's own visible flag stays TRUE under a
    // hidden parent, which would keep hidden rows in the chain
    if(!current || !gtk_widget_get_visible(tv_cell)) continue;

    if(!first)
    {
      first = previous = current;
      continue;
    }
    g_object_set_data(G_OBJECT(previous), "meta_next", current);
    g_object_set_data(G_OBJECT(current), "meta_prev", previous);
    previous = current;
  }
  if(first)
  {
    g_object_set_data(G_OBJECT(previous), "meta_next", first);
    g_object_set_data(G_OBJECT(first), "meta_prev", previous);
  }
}

void gui_reset(dt_lib_module_t *self)
{
  DT_ENTER_GUI_UPDATE();
  dt_pthread_mutex_lock(&darktable.metadata_threadsafe);
  for(GList *iter = dt_metadata_get_list(); iter; iter = iter->next)
  {
    dt_metadata_t *metadata = (dt_metadata_t *)iter->data;

    if(!metadata->internal && metadata->visible)
    {
      GtkTextView *textview = _get_textview_by_key(metadata->key, self);
      if(!textview) continue;
      GtkTextBuffer *buffer = gtk_text_view_get_buffer(textview);
      gtk_text_buffer_set_text(buffer, "", -1);
    }
  }
  dt_pthread_mutex_unlock(&darktable.metadata_threadsafe);
  DT_LEAVE_GUI_UPDATE();

  _write_metadata(self);
}

static void _set_text_activated(GSimpleAction *action,
                                GVariant *parameter,
                                gpointer user_data)
{
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(user_data));
  gtk_text_buffer_set_text(buffer, g_variant_get_string(parameter, NULL), -1);
}

// while the selected images disagree on a field, a right-click offers their
// values instead of the text view's own context menu
static void _textview_secondary_pressed(GtkGestureSingle *gesture,
                                        const int n_press,
                                        const double x,
                                        const double y,
                                        dt_lib_module_t *self)
{
  GtkWidget *textview = dt_gui_get_widget(gesture);
  if(!_is_leave_unchanged(GTK_TEXT_VIEW(textview))) return;

  const dt_lib_metadata_t *d = self->data;
  const uint32_t key = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(textview), "key"));
  GList *texts = g_hash_table_lookup(d->metadata_texts, GINT_TO_POINTER(key));
  if(!texts) return;

  // keeps the text view's own gesture from opening its context menu as well
  dt_gui_claim(gesture);

  if(!gtk_widget_get_action_group(textview, "metadata"))
  {
    const GActionEntry entries[] = { { "set-text", _set_text_activated, "s" } };
    GSimpleActionGroup *group = g_simple_action_group_new();
    g_action_map_add_action_entries(G_ACTION_MAP(group), entries,
                                    G_N_ELEMENTS(entries), textview);
    gtk_widget_insert_action_group(textview, "metadata", G_ACTION_GROUP(group));
    g_object_unref(group);
  }

  GMenu *menu = g_menu_new();
  for(GList *item = texts; item; item = item->next)
  {
    gchar *label = dt_str_unmnemonic(item->data);
    GMenuItem *mi = g_menu_item_new(label, NULL);
    g_free(label);
    g_menu_item_set_action_and_target_value(mi, "metadata.set-text",
                                            g_variant_new_string(item->data));
    g_menu_append_item(menu, mi);
    g_object_unref(mi);
  }

  GtkWidget *popover = dt_gui_popover_menu_from_model(textview, menu);
  g_object_unref(menu);
  const GdkRectangle rect = { x, y, 1, 1 };
  gtk_popover_set_pointing_to(GTK_POPOVER(popover), &rect);
  gtk_popover_popup(GTK_POPOVER(popover));
}

static void _metadata_reset_cb(GtkGestureSingle *gesture, int n_press,
                                  double x, double y,
                                  GtkWidget *widget)
{
  if(n_press >= 2)
  {
    g_object_set_data(G_OBJECT(widget), "tv_multiple", GINT_TO_POINTER(FALSE));
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget));
    if(gtk_text_buffer_get_char_count(buffer))
      gtk_text_buffer_set_text(buffer, "", -1);
    else
      g_signal_emit_by_name(G_OBJECT(buffer), "changed"); // even if unchanged
  }
}

static GtkTextView *_add_grid_row(dt_metadata_t *metadata, int row,
                                  const int occurrence, dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;

  GtkGrid *grid = GTK_GRID(d->grid);
  gtk_grid_insert_row(GTK_GRID(d->grid), row);
  GtkWidget *label = dt_ui_label_new(metadata->name);
  gtk_widget_set_halign(label, GTK_ALIGN_FILL);
  gtk_widget_set_valign(label, GTK_ALIGN_START);
  GtkWidget *labelev = gtk_event_box_new();
  // the IPTC reference carries a help text, requirement and format per
  // property; append what the tag has when it is a known IPTC one
  GString *tip = g_string_new(_("double-click to reset"));
  dt_ipmd_tag_info_t ipmd;
  if(dt_ipmd_tag_lookup(metadata->tagname, &ipmd))
  {
    const dt_ipmd_data_t *src = ipmd.member ? ipmd.member : ipmd.top;
    if(src)
    {
      if(src->helptext) g_string_append_printf(tip, "\n\n%s", src->helptext);
      if(src->isrequired && g_strcmp0(src->isrequired, "0") != 0) g_string_append(tip, _("\nrequired"));
      if(g_strcmp0(src->datatype, "number") == 0) g_string_append(tip, _("\nnumeric value expected"));
    }
  }
  gtk_widget_set_tooltip_text(labelev, tip->str);
  g_string_free(tip, TRUE);
  gtk_widget_add_events(labelev, GDK_BUTTON_PRESS_MASK);
  gtk_container_add(GTK_CONTAINER(labelev), label);
  g_object_set_data(G_OBJECT(labelev), "label", label);
  gtk_grid_attach(grid, labelev, 0, row, 1, 1);
  // indent the struct member labels under their section header
  if(strchr(metadata->tagname, '/'))
    gtk_widget_set_margin_start(labelev, DT_PIXEL_APPLY_DPI(10));

  GtkWidget *textview = gtk_text_view_new();
  // one action per row; the value rows of a key carry an occurrence suffix
  // so their names stay unique
  char action_name[256];
  if(occurrence > 0)
    g_snprintf(action_name, sizeof(action_name), "%s v%d", metadata->name, occurrence);
  else if(occurrence < 0)
    g_snprintf(action_name, sizeof(action_name), "%s new%d", metadata->name, ++d->add_counter);
  else
    g_strlcpy(action_name, metadata->name, sizeof(action_name));
  dt_action_define(DT_ACTION(self), NULL, action_name, textview, &dt_action_def_entry);
  gtk_widget_set_tooltip_text(textview,
            _("metadata text"
            "\nctrl+enter inserts a new line (caution, may not be compatible with standard metadata)"
            "\nif <leave unchanged> selected images have different metadata"
            "\nin that case, right-click gives the possibility to choose one of them"
            "\nescape to exit the popup window"));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(textview));
  g_object_set_data(G_OBJECT(textview), "tv_multiple", GINT_TO_POINTER(FALSE));
  g_object_set_data(G_OBJECT(textview), "text_orig", NULL);
  g_object_set_data(G_OBJECT(textview), "key", GINT_TO_POINTER(metadata->key));
  g_object_set_data(G_OBJECT(textview), "tagname", metadata->tagname);

  GtkWidget *unchanged = gtk_label_new(_("<leave unchanged>"));
  gtk_widget_set_name(unchanged, "dt-metadata-multi");
  gtk_widget_set_visible(unchanged, FALSE);
  gtk_text_view_add_child_in_window(GTK_TEXT_VIEW(textview), unchanged, GTK_TEXT_WINDOW_WIDGET, 0, 0);

  // per-field vertical drag-resize with the height saved per field in
  // darktablerc; users rely on enlarging fields for long values
  gchar *setting_name = g_strdup_printf("plugins/lighttable/metadata/%s_text_height", dt_metadata_get_tag_subkey(metadata->tagname));
  GtkWidget *swindow = dt_ui_resize_wrap(GTK_WIDGET(textview), 100, setting_name);
  d->setting_names = g_list_append(d->setting_names, setting_name);
  g_object_set_data(G_OBJECT(swindow), "key", GINT_TO_POINTER(metadata->key));
  g_object_set_data(G_OBJECT(swindow), "textview", textview);

  gtk_grid_attach(grid, swindow, 1, row, 1, 1);
  gtk_widget_set_hexpand(swindow, TRUE);

  //workaround for a Gtk issue where the textview does not wrap correctly
  //while resizing the panel or typing into the widget
  //reported upstream to https://gitlab.gnome.org/GNOME/gtk/-/issues/4042
  //see also discussions on https://github.com/darktable-org/darktable/pull/10584
  GtkScrolledWindow *realsw = GTK_SCROLLED_WINDOW(gtk_widget_get_parent(textview));
  gtk_scrolled_window_set_policy(realsw, GTK_POLICY_EXTERNAL, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_min_content_width(realsw, DT_PIXEL_APPLY_DPI(30));

  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(textview), GTK_WRAP_WORD_CHAR);
  gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(textview), FALSE);
  gtk_widget_add_events(textview, GDK_FOCUS_CHANGE_MASK | GDK_ENTER_NOTIFY_MASK);
  dt_gui_connect_key(textview, _key_pressed_cb, self);
  // tab navigation runs from the key controller above, which can consume
  // the event; see _key_pressed_cb
  GtkGestureSingle *secondary = dt_gui_connect_click(textview, _textview_secondary_pressed,
                                                     NULL, self);
  gtk_gesture_single_set_button(secondary, GDK_BUTTON_SECONDARY);
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(secondary),
                                             GTK_PHASE_TARGET);
  dt_gui_connect_click_all(labelev, _metadata_reset_cb, NULL, textview);
  g_signal_connect(buffer, "changed", G_CALLBACK(_textbuffer_changed), self);
  gtk_widget_set_hexpand(textview, TRUE);
  gtk_widget_set_vexpand(textview, TRUE);

  // the group header owns the +/− controls for struct families now; every
  // row still remembers its label so a marked-for-removal row can dim it
  g_object_set_data(G_OBJECT(textview), "label_widget", labelev);

  // rows added at runtime (the + button) would stay hidden while the grid
  // carries no_show_all; dt_ui_resize_wrap hands back an event box around a
  // scroll wrap, so show the wrapper recursively and re-hide the
  // "<leave unchanged>" child, which _textbuffer_changed reveals later
  gtk_widget_show(label);
  gtk_widget_show(labelev);
  gtk_widget_show_all(swindow);
  gtk_widget_set_visible(unchanged, FALSE);

  d->num_grid_rows++;

  return GTK_TEXT_VIEW(textview);
}

// rebuilds every grid row: one per definition, plus one per further stored
// value of that key. the extra rows exist for a single-image selection only,
// where they map one-to-one onto the values the xmp writer pairs into Bag
// items; with several images selected the union of their values has no such
// meaning and the rows keep the old single-entry display
// − removes one instance of the family: the i-th value row of every member
// goes together, which keeps the parallel arrays the writer pairs into Bag
// items aligned. unsaved rows disappear at once, stored rows are marked
static void _group_remove_clicked(GtkButton *button, dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;
  GList *members = g_object_get_data(G_OBJECT(button), "members");
  const int instance = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "instance"));

  for(GList *m = members; m; m = m->next)
  {
    const dt_metadata_t *member = m->data;
    for(unsigned int row = 0; row < d->num_grid_rows; row++)
    {
      GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, row);
      if(!cell) continue;
      GtkTextView *tv = g_object_get_data(G_OBJECT(cell), "textview");
      if(!tv) continue;
      if(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tv), "key")) != member->key)
        continue;
      if(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tv), "instance")) != instance)
        continue;
      _remove_value_row(tv, self);
      break;
    }
  }

  // an empty group whose last row was taken away leaves the header behind;
  // nothing to group anymore, so the header goes too
  const char *fam = g_object_get_data(G_OBJECT(button), "family");
  for(unsigned int row = 0; row < d->num_grid_rows; row++)
  {
    GtkWidget *hcell = gtk_grid_get_child_at(GTK_GRID(d->grid), 0, row);
    if(!hcell) continue;
    const char *hfam = g_object_get_data(G_OBJECT(hcell), "family");
    if(!hfam || !fam || g_strcmp0(hfam, fam) != 0) continue;
    if(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(hcell), "instance")) != instance)
      continue;
    gboolean any = FALSE;
    for(GList *m = members; m && !any; m = m->next)
    {
      const dt_metadata_t *member = m->data;
      for(unsigned int row2 = 0; row2 < d->num_grid_rows && !any; row2++)
      {
        GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, row2);
        if(!cell) continue;
        GtkTextView *tv = g_object_get_data(G_OBJECT(cell), "textview");
        if(!tv) continue;
        if(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tv), "key")) != member->key)
          continue;
        if(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tv), "instance")) != instance)
          continue;
        any = TRUE;
      }
    }
    if(!any)
    {
      gtk_grid_remove_row(GTK_GRID(d->grid), row);
      d->num_grid_rows--;
      break;
    }
  }

  _update_layout(self);
  _update_apply_button(self);
}

// + appends one empty instance at the end of the family's block: one new row
// per member, so the new group starts life complete. positional insertion
// would mean reordering every member's value list at once and is deferred
static void _group_add_clicked(GtkButton *button, dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;
  const char *family = g_object_get_data(G_OBJECT(button), "family");
  GList *members = g_object_get_data(G_OBJECT(button), "members");
  if(!family || !members) return;

  int last_instance = -1;
  int family_end = -1;
  for(unsigned int row = 0; row < d->num_grid_rows; row++)
  {
    GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, row);
    if(cell)
    {
      GtkTextView *tv = g_object_get_data(G_OBJECT(cell), "textview");
      if(tv)
      {
        const char *tag = g_object_get_data(G_OBJECT(tv), "tagname");
        if(tag && strchr(tag, '/') && g_str_has_prefix(tag, family))
        {
          const int inst = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tv), "instance"));
          if(inst > last_instance) last_instance = inst;
          family_end = (int)row;
        }
        continue;
      }
    }
    GtkWidget *hcell = gtk_grid_get_child_at(GTK_GRID(d->grid), 0, row);
    const char *hfam = hcell ? g_object_get_data(G_OBJECT(hcell), "family") : NULL;
    if(hfam && g_strcmp0(hfam, family) == 0) family_end = (int)row;
  }
  if(last_instance < 0) return;

  dt_ipmd_tag_info_t info = { 0 };
  const char *header_name = family;
  if(dt_ipmd_tag_lookup(((const dt_metadata_t *)members->data)->tagname, &info)
     && info.top && info.top->name)
    header_name = info.top->name;

  int row = _struct_header_row(d, header_name, family, family_end + 1,
                               members, last_instance + 1, TRUE, self);
  GtkTextView *first_new = NULL;
  for(GList *m = members; m; m = m->next)
  {
    GtkTextView *tv = _add_grid_row((dt_metadata_t *)m->data, row++,
                                    last_instance + 1, self);
    _fill_one_textview(tv, 2, NULL, FALSE);
    g_object_set_data(G_OBJECT(tv), "instance",
                      GINT_TO_POINTER(last_instance + 1));
    if(!first_new) first_new = tv;
  }

  // with a second block on screen the remove button of every header of the
  // family becomes meaningful again
  for(unsigned int r = 0; r < d->num_grid_rows; r++)
  {
    GtkWidget *hcell = gtk_grid_get_child_at(GTK_GRID(d->grid), 0, r);
    if(!hcell) continue;
    const char *hfam = g_object_get_data(G_OBJECT(hcell), "family");
    if(!hfam || g_strcmp0(hfam, family) != 0) continue;
    GtkWidget *btn = g_object_get_data(G_OBJECT(hcell), "rem_btn");
    if(btn) gtk_widget_set_sensitive(btn, TRUE);
  }

  if(first_new) gtk_widget_grab_focus(GTK_WIDGET(first_new));
  _update_layout(self);
}

// inserts one section header row at `row` and returns the row the member rows
// belong at. `members` non-NULL (multi-occurrence struct family, single-image
// selection) puts the group's +/− on the header; the label carries the family
// and the remove button as qdata, and the row carries no textview, so the row
// loops skip it
static int _struct_header_row(dt_lib_metadata_t *d,
                              const char *header_name,
                              const char *family,
                              int row,
                              GList *members,
                              int instance,
                              gboolean can_remove,
                              dt_lib_module_t *self)
{
  gtk_grid_insert_row(GTK_GRID(d->grid), row);
  GtkWidget *header = gtk_label_new(header_name);
  gtk_widget_set_halign(header, GTK_ALIGN_START);
  gtk_style_context_add_class(gtk_widget_get_style_context(header),
                              "dt-metadata-struct-header");
  gtk_grid_attach(GTK_GRID(d->grid), header, 0, row, 1, 1);
  // the grid carries no_show_all, so a header added at runtime (the +
  // button) would stay invisible until the next rebuild without this
  gtk_widget_show(header);
  if(family)
  {
    g_object_set_data_full(G_OBJECT(header), "family", g_strdup(family), g_free);
  }

  if(members)
  {
    GtkWidget *btnbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(btnbox),
                                "dt-metadata-group-buttons");
    GtkWidget *btn_add = gtk_button_new_with_label("+");
    GtkWidget *btn_rem = gtk_button_new_with_label("\xe2\x88\x92");
    gtk_widget_set_tooltip_text(btn_add,
        _("append a new empty group of the fields below"));
    gtk_widget_set_tooltip_text(btn_rem,
        _("remove this group from every field below"));
    g_object_set_data_full(G_OBJECT(btn_add), "family", g_strdup(family), g_free);
    g_object_set_data_full(G_OBJECT(btn_rem), "family", g_strdup(family), g_free);
    g_object_set_data(G_OBJECT(btn_add), "instance", GINT_TO_POINTER(instance));
    g_object_set_data(G_OBJECT(btn_rem), "instance", GINT_TO_POINTER(instance));
    g_object_set_data_full(G_OBJECT(btn_add), "members",
                           g_list_copy((GList *)members),
                           (GDestroyNotify)g_list_free);
    g_object_set_data_full(G_OBJECT(btn_rem), "members",
                           g_list_copy((GList *)members),
                           (GDestroyNotify)g_list_free);
    g_object_set_data(G_OBJECT(header), "rem_btn", btn_rem);
    g_object_set_data(G_OBJECT(header), "instance", GINT_TO_POINTER(instance));
    gtk_widget_set_sensitive(btn_rem, can_remove);
    g_signal_connect(btn_add, "clicked", G_CALLBACK(_group_add_clicked), self);
    g_signal_connect(btn_rem, "clicked", G_CALLBACK(_group_remove_clicked), self);
    dt_gui_box_add(GTK_BOX(btnbox), btn_add);
    dt_gui_box_add(GTK_BOX(btnbox), btn_rem);
    // one entry line tall, so a row's height never depends on its buttons
    const gint btn_h = DT_PIXEL_APPLY_DPI(8);
    gtk_widget_set_size_request(btn_add, -1, btn_h);
    gtk_widget_set_size_request(btn_rem, -1, btn_h);
    // the value column, right-aligned: a third column would reserve its
    // width on every row and keep the entry fields from filling theirs
    gtk_widget_set_halign(btnbox, GTK_ALIGN_END);
    gtk_widget_set_valign(btnbox, GTK_ALIGN_CENTER);
    gtk_grid_attach(GTK_GRID(d->grid), btnbox, 1, row, 1, 1);
    gtk_widget_show_all(btnbox);
  }

  d->num_grid_rows++;
  return row + 1;
}

// whether a plain (non-struct) tag may hold several stored values: the IPTC
// reference marks the multi-occurrence tops; unknown tags stay single-valued
static gboolean _tag_is_multi(const char *tagname)
{
  dt_ipmd_tag_info_t info = { 0 };
  return dt_ipmd_tag_lookup(tagname, &info) && info.top
      && g_strcmp0(info.top->propoccurrence, "multi") == 0;
}

// +/− on the value rows of a plain multi-occurrence tag ride in the entry
// column next to their row instead of in a grid column of their own: a
// third column reserves its width on every row of the panel, including the
// single-valued tags that never get a button. the first row never carries
// −, so the key always keeps at least one row; its text can be cleared to
// empty the stored value. the last row of the family carries +, so the new
// row appears right below the button that spawns it
static GtkWidget *_plain_value_cell(dt_lib_module_t *self, const int row)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;
  GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, row);
  if(!cell || g_object_get_data(G_OBJECT(cell), "wrapped"))
    return cell;

  GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
  g_object_set_data(G_OBJECT(hbox), "wrapped", GINT_TO_POINTER(TRUE));
  // the row lookups read the textview and key off the entry column's child;
  // the wrapper carries them so they keep working unchanged
  g_object_set_data(G_OBJECT(hbox), "textview",
                    g_object_get_data(G_OBJECT(cell), "textview"));
  g_object_set_data(G_OBJECT(hbox), "key",
                    g_object_get_data(G_OBJECT(cell), "key"));
  // the grid's remove destroys the child when it holds the only live
  // reference, so the widget is ref-held across the move into the wrapper
  g_object_ref(cell);
  gtk_container_remove(GTK_CONTAINER(d->grid), cell);
  gtk_grid_attach(GTK_GRID(d->grid), hbox, 1, row, 1, 1);
  dt_gui_box_add(hbox, cell);
  gtk_widget_set_hexpand(cell, TRUE);
  gtk_widget_show(hbox);
  g_object_unref(cell);
  return hbox;
}

static void _set_row_buttons(dt_lib_module_t *self, const int row,
                             const dt_metadata_t *metadata,
                             const int occurrence, const gboolean with_plus)
{
  GtkWidget *cell = _plain_value_cell(self, row);
  if(!cell) return;

  GtkWidget *old = g_object_get_data(G_OBJECT(cell), "btnbox");
  if(old) gtk_widget_destroy(old);

  GtkWidget *btnbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
  gtk_style_context_add_class(gtk_widget_get_style_context(btnbox),
                              "dt-metadata-group-buttons");
  if(occurrence > 0)
  {
    GtkWidget *btn = gtk_button_new_with_label("\xe2\x88\x92");
    gtk_widget_set_tooltip_text(btn, _("remove this value"));
    g_object_set_data(G_OBJECT(btn), "rem_key", GINT_TO_POINTER(metadata->key));
    g_object_set_data(G_OBJECT(btn), "rem_occurrence",
                      GINT_TO_POINTER(occurrence));
    g_signal_connect(btn, "clicked", G_CALLBACK(_plain_remove_clicked), self);
    dt_gui_box_add(btnbox, btn);
  }
  if(with_plus)
  {
    GtkWidget *btn = gtk_button_new_with_label("+");
    gtk_widget_set_tooltip_text(btn, _("append another value of this tag"));
    g_object_set_data(G_OBJECT(btn), "add_key", GINT_TO_POINTER(metadata->key));
    g_signal_connect(btn, "clicked", G_CALLBACK(_plain_add_clicked), self);
    dt_gui_box_add(btnbox, btn);
  }
  gtk_widget_set_halign(btnbox, GTK_ALIGN_END);
  gtk_widget_set_valign(btnbox, GTK_ALIGN_CENTER);
  g_object_set_data(G_OBJECT(cell), "btnbox", btnbox);
  dt_gui_box_add(cell, btnbox);
  gtk_widget_show_all(btnbox);
}

// places the buttons of a plain tag's value rows: every occurrence row gets
// −, the family's last row additionally gets +
static void _refresh_plain_family_buttons(dt_lib_module_t *self, const int key)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;
  dt_metadata_t *metadata = dt_metadata_get_metadata_by_keyid(key);
  if(!metadata) return;

  int rows[128];
  int n = 0;
  for(unsigned int row = 0; row < d->num_grid_rows && n < 128; row++)
  {
    GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, row);
    if(!cell) continue;
    GtkTextView *tv = g_object_get_data(G_OBJECT(cell), "textview");
    if(!tv) continue;
    if(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tv), "key")) != key) continue;
    rows[n++] = (int)row;
  }

  for(int i = 0; i < n; i++)
  {
    GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, rows[i]);
    if(!cell) continue;
    GtkTextView *tv = g_object_get_data(G_OBJECT(cell), "textview");
    if(!tv) continue;
    const int occurrence =
        GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tv), "occurrence"));
    _set_row_buttons(self, rows[i], metadata, occurrence, i == n - 1);
  }
}

static void _plain_remove_clicked(GtkButton *button, dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;
  const int key = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "rem_key"));
  const int occurrence =
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "rem_occurrence"));

  for(unsigned int row = 0; row < d->num_grid_rows; row++)
  {
    GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, row);
    if(!cell) continue;
    GtkTextView *tv = g_object_get_data(G_OBJECT(cell), "textview");
    if(!tv) continue;
    if(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tv), "key")) != key) continue;
    if(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tv), "occurrence"))
       != occurrence)
      continue;
    _remove_value_row(tv, self);
    break;
  }

  _refresh_plain_family_buttons(self, key);
  _update_layout(self);
  _update_apply_button(self);
}

// + appends an empty occurrence row after the tag's last value row; the
// writer pairs the rows in grid order, so appending keeps the positions
static void _plain_add_clicked(GtkButton *button, dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;
  dt_metadata_t *metadata = dt_metadata_get_metadata_by_keyid(
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "add_key")));
  if(!metadata) return;

  int family_end = -1;
  int count = 0;
  for(unsigned int row = 0; row < d->num_grid_rows; row++)
  {
    GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(d->grid), 1, row);
    if(!cell) continue;
    GtkTextView *tv = g_object_get_data(G_OBJECT(cell), "textview");
    if(!tv) continue;
    if(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tv), "key"))
       != metadata->key)
      continue;
    family_end = (int)row;
    count++;
  }
  if(family_end < 0) return;

  family_end++;
  GtkTextView *tv = _add_grid_row(metadata, family_end, count, self);
  g_object_set_data(G_OBJECT(tv), "occurrence", GINT_TO_POINTER(count));
  _fill_one_textview(tv, count, NULL, FALSE);
  _refresh_plain_family_buttons(self, metadata->key);
  _update_layout(self);
  gtk_widget_grab_focus(GTK_WIDGET(tv));
}

// emits every grid row. plain keys keep one row each, plus one row per further
// stored value on a single-image selection. multi-occurrence struct families
// the panel renders one group per contiguous run of a struct family, so a
// display order that interleaves other keys between the members of one
// family would tear its groups apart. the definitions are therefore walked
// with each family's members gathered at the position of its first member,
// in their display order inside the family; the shared list keeps the
// user's true order for the preferences dialog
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

// become instance-major: one header plus one row per member per instance, so
// a group reads as a record, members are the columns and the instances the
// rows. shared by both fill paths
static void _emit_metadata_rows(dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;

  int row = 0;
  dt_pthread_mutex_lock(&darktable.metadata_threadsafe);
  GPtrArray *defs = _gathered_definitions();
  for(guint k = 0; k < defs->len;)
  {
    dt_metadata_t *metadata = defs->pdata[k];
    if(metadata->internal)
    {
      k++;
      continue;
    }

    const char *slash = strchr(metadata->tagname, '/');
    if(!slash)
    {
      const int count = GPOINTER_TO_INT(g_hash_table_lookup(
          d->metadata_counts, GINT_TO_POINTER(metadata->key)));
      const GList *texts = g_hash_table_lookup(
          d->metadata_texts, GINT_TO_POINTER(metadata->key));

      const gboolean multi =
          d->act_on_count == 1 && _tag_is_multi(metadata->tagname);
      GtkTextView *tv = _add_grid_row(metadata, row++, 0, self);
      g_object_set_data(G_OBJECT(tv), "occurrence", GINT_TO_POINTER(0));
      _fill_one_textview(tv, count, texts ? texts->data : NULL, texts != NULL);

      if(d->act_on_count == 1 && texts && texts->next)
      {
        int occurrence = 1;
        for(const GList *t = texts->next; t; t = t->next, occurrence++)
        {
          GtkTextView *extra = _add_grid_row(metadata, row++, occurrence, self);
          g_object_set_data(G_OBJECT(extra), "occurrence",
                            GINT_TO_POINTER(occurrence));
          _fill_one_textview(extra, count, (const char *)t->data, TRUE);
        }
      }
      if(multi) _refresh_plain_family_buttons(self, metadata->key);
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
      if(!s || strncmp(member->tagname, metadata->tagname,
                       slash - metadata->tagname) != 0)
        break;
      members = g_list_append(members, member);
      if(d->act_on_count == 1)
      {
        const GList *texts = g_hash_table_lookup(
            d->metadata_texts, GINT_TO_POINTER(member->key));
        const int len = g_list_length((GList *)texts);
        if(len > instances) instances = len;
      }
      k2++;
    }

    dt_ipmd_tag_info_t info = { 0 };
    gboolean multi = FALSE;
    if(dt_iptc_reference_ensure_loaded()
       && dt_ipmd_tag_lookup(metadata->tagname, &info)
       && info.top)
      multi = g_strcmp0(info.top->propoccurrence, "multi") == 0;

    const char *header_name = metadata->tagname;
    if(info.top && info.top->name) header_name = info.top->name;
    char *family = g_strndup(metadata->tagname, slash - metadata->tagname);

    for(int instance = 0; instance < instances; instance++)
    {
      gboolean has_value = FALSE;
      for(const GList *m = members; m && !has_value; m = m->next)
        has_value = g_list_nth((GList *)g_hash_table_lookup(
            d->metadata_texts, GINT_TO_POINTER(((dt_metadata_t *)m->data)->key)),
            instance) != NULL;

      const gboolean with_buttons = multi && d->act_on_count == 1;
      row = _struct_header_row(d, header_name, family, row,
                               with_buttons ? members : NULL,
                               instance, with_buttons, self);

      for(const GList *m = members; m; m = m->next)
      {
        const dt_metadata_t *member = m->data;
        const int count = GPOINTER_TO_INT(g_hash_table_lookup(
            d->metadata_counts, GINT_TO_POINTER(member->key)));
        const GList *texts = g_hash_table_lookup(
            d->metadata_texts, GINT_TO_POINTER(member->key));
        const GList *node = g_list_nth((GList *)texts, instance);
        GtkTextView *tv = _add_grid_row((dt_metadata_t *)member, row++,
                                        instance, self);
        _fill_one_textview(tv, count, node ? (const char *)node->data : NULL,
                           node != NULL);
        g_object_set_data(G_OBJECT(tv), "instance",
                          GINT_TO_POINTER(instance));
      }
    }

    g_list_free(members);
    g_free(family);

    k = k2;
  }
  g_ptr_array_free(defs, TRUE);
  dt_pthread_mutex_unlock(&darktable.metadata_threadsafe);
}

static void _rebuild_rows(dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;

  for(int i = d->num_grid_rows - 1; i >= 0; i--)
    gtk_grid_remove_row(GTK_GRID(d->grid), i);

  // the rows are recreated below, so the setting names they registered are
  // due again; the settings themselves live in the config, not here
  g_list_free_full(d->setting_names, g_free);
  d->setting_names = NULL;

  d->num_grid_rows = 0;

  gtk_widget_set_no_show_all(d->grid, FALSE);

  _emit_metadata_rows(self);

  gtk_widget_show_all(d->grid);
  gtk_widget_set_no_show_all(d->grid, TRUE);
  // the show_all above re-shows every row; re-apply definition visibility
  // and the tab chain to the fresh widgets
  _update_layout(self);
}

static void _toggled_callback(gchar *path_str,
                              gpointer user_data,
                              const int column)
{
  GtkListStore *store = (GtkListStore *)user_data;
  GtkTreeIter iter;
  GtkTreePath *path = gtk_tree_path_new_from_string(path_str);
  gboolean toggle;

  gtk_tree_model_get_iter(GTK_TREE_MODEL(store), &iter, path);
  gtk_tree_model_get(GTK_TREE_MODEL(store), &iter, column, &toggle, -1);
  gtk_list_store_set(store, &iter, column, !toggle, -1);

  gtk_tree_path_free(path);
}

static void _visible_toggled_callback(GtkCellRendererToggle *cell_renderer,
                                      gchar *path_str,
                                      gpointer user_data)
{
  _toggled_callback(path_str, user_data, DT_METADATA_PREF_COL_VISIBLE);
}

static void _private_toggled_callback(GtkCellRendererToggle *cell_renderer,
                                      gchar *path_str,
                                      gpointer user_data)
{
  _toggled_callback(path_str, user_data, DT_METADATA_PREF_COL_PRIVATE);
}

static void _display_name_edited_callback(GtkCellRenderer *renderer,
                                          gchar *path_str,
                                          gchar *new_text,
                                          gpointer user_data)
{
  GtkListStore *store = (GtkListStore *)user_data;
  GtkTreeIter iter;
  GtkTreePath *path = gtk_tree_path_new_from_string(path_str);

  gtk_tree_model_get_iter(GTK_TREE_MODEL(store), &iter, path);
  gtk_list_store_set(store, &iter, DT_METADATA_PREF_COL_NAME, new_text, -1);
  gtk_tree_path_free(path);
}

static gboolean _find_metadata_iter_per_text(GtkTreeModel *model, GtkTreeIter *iter, gint col, const char *text)
{
  if(!text) return FALSE;
  GtkTreeIter it;
  gboolean valid = gtk_tree_model_get_iter_first(model, &it);
  char *name;
  while(valid)
  {
    gtk_tree_model_get(model, &it, col, &name, -1);
    const gboolean found = g_strcmp0(text, name) == 0;
    g_free(name);
    if(found)
    {
      if(iter) *iter = it;
      return TRUE;
    }
    valid = gtk_tree_model_iter_next(model, &it);
  }
  return FALSE;
}

static void _add_selected_metadata(GList *tags, dt_lib_metadata_t *d)
{
  for(GList *item = tags; item; item = g_list_next(item))
  {
    const dt_metadata_tag_t *tag = item->data;
    const char *name = tag->name ? tag->name : dt_metadata_get_tag_subkey(tag->tagname);

    GtkTreeIter iter;
    if(!_find_metadata_iter_per_text(GTK_TREE_MODEL(d->liststore), NULL, DT_METADATA_PREF_COL_TAGNAME, tag->tagname))
    {
      gtk_list_store_insert_with_values(d->liststore, &iter, -1,
                         DT_METADATA_PREF_COL_KEY, -1,  // -1 indicates a new entry
                         DT_METADATA_PREF_COL_TAGNAME, tag->tagname,
                         DT_METADATA_PREF_COL_NAME, name,
                         DT_METADATA_PREF_COL_VISIBLE, TRUE,
                         DT_METADATA_PREF_COL_PRIVATE, FALSE,
                         -1);

      GtkTreeSelection *selection = gtk_tree_view_get_selection(d->tree_view);
      gtk_tree_selection_select_iter(selection, &iter);
    }
  }
  dt_metadata_tag_list_free(tags);
}

static void _metadata_activated(GtkTreeView *tree_view,
                                GtkTreePath *path,
                                GtkTreeViewColumn *column,
                                dt_lib_metadata_t *d)
{
  _add_selected_metadata(dt_metadata_tags_get_selected(), d);
}

// dialog to add metadata tag into the formula list
// "add" keeps the dialog open so the user can add several tags in a row; "done"
// or closing the window destroys it. a response handler rather than a
// gtk_dialog_run() re-run loop, which hangs on re-show when the retained
// selection is a struct header row
static void _add_tag_dialog_response(GtkDialog *dialog, GtkResponseType response, gpointer user_data)
{
  // "add" adds and keeps the dialog open; "done" adds then closes. duplicates
  // are a no-op (_add_selected_metadata skips a tag already in the table), so
  // finishing right after an add does not double-insert
  if(response == GTK_RESPONSE_ACCEPT || response == GTK_RESPONSE_NONE)
    _add_selected_metadata(dt_metadata_tags_get_selected(), (dt_lib_metadata_t *)user_data);

  if(response != GTK_RESPONSE_ACCEPT)
    gtk_widget_destroy(GTK_WIDGET(dialog));
}

static void _add_tag_button_clicked(GtkButton *button, dt_lib_metadata_t *d)
{
  GtkWidget *dialog = dt_metadata_tags_dialog(d->dialog, _metadata_activated, d);

#ifdef GDK_WINDOWING_QUARTZ
  dt_osx_disallow_fullscreen(dialog);
#endif

  g_signal_connect(dialog, "response", G_CALLBACK(_add_tag_dialog_response), d);
  gtk_widget_show_all(dialog);
}

static void _delete_tag_button_clicked(GtkButton *button, dt_lib_metadata_t *d)
{
  GtkTreeIter iter;
  GtkTreeModel *model = GTK_TREE_MODEL(d->liststore);
  GtkTreeSelection *selection = gtk_tree_view_get_selection(d->tree_view);
  if(gtk_tree_selection_get_selected(selection, &model, &iter))
  {
    uint32_t key;
    gtk_tree_model_get(model, &iter,
                       DT_METADATA_PREF_COL_KEY, &key,
                       -1);
    if(key != -1)
      d->metadata_to_delete = g_list_prepend(d->metadata_to_delete,
                                             GINT_TO_POINTER(key));
    gtk_list_store_remove(d->liststore, &iter);
  }
}

static void _drag_data_inserted(GtkTreeModel *tree_model, GtkTreePath *path, GtkTreeIter *iter, dt_lib_metadata_t *d)
{
  d->needs_rebuild = TRUE;
}


static void _fill_grid(dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;

  for(int32_t i = d->num_grid_rows - 1; i >= 0; i--)
    gtk_grid_remove_row(GTK_GRID(d->grid), i);

  g_hash_table_foreach(d->metadata_texts, _free_list_entry, NULL);
  g_hash_table_destroy(d->metadata_texts);
  g_hash_table_destroy(d->metadata_counts);

  d->metadata_texts = g_hash_table_new(NULL, NULL);
  d->metadata_counts = g_hash_table_new(NULL, NULL);
  d->metadata_to_delete = NULL;

  d->num_grid_rows = 0;
  d->add_counter = 0;

  gtk_widget_set_no_show_all(d->grid, FALSE);

  // seed one empty entry per definition so the emitter's lookups and the
  // config-path resets find every key
  dt_pthread_mutex_lock(&darktable.metadata_threadsafe);
  for(GList *iter = dt_metadata_get_list(); iter; iter = iter->next)
  {
    dt_metadata_t *metadata = (dt_metadata_t *)iter->data;

    if(metadata->internal)
      continue;

    g_hash_table_insert(d->metadata_texts,
                        GINT_TO_POINTER(metadata->key),
                        NULL);
    g_hash_table_insert(d->metadata_counts,
                        GINT_TO_POINTER(metadata->key),
                        GINT_TO_POINTER(0));
  }
  dt_pthread_mutex_unlock(&darktable.metadata_threadsafe);

  _emit_metadata_rows(self);

  gtk_widget_show_all(d->grid);
  gtk_widget_set_no_show_all(d->grid, TRUE);
  _update_layout(self);
  dt_lib_gui_queue_update(self);
}

static void _menuitem_preferences(GSimpleAction *action,
                                  GVariant *parameter,
                                  gpointer user_data)
{
  dt_lib_module_t *self = (dt_lib_module_t *)user_data;
  dt_lib_metadata_t *d = (dt_lib_metadata_t *)self->data;

  GtkCellEditable *active_editable = NULL;

  g_list_free(d->metadata_to_delete);
  d->metadata_to_delete = NULL;

  GtkWidget *win = dt_ui_main_window(darktable.gui->ui);
  GtkWidget *dialog = gtk_dialog_new_with_buttons(_("metadata settings"), GTK_WINDOW(win),
                                                  GTK_DIALOG_DESTROY_WITH_PARENT,
                                                  _("_cancel"), GTK_RESPONSE_NONE,
                                                  _("_save"), GTK_RESPONSE_ACCEPT, NULL);
  d->dialog = dialog;
  gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
  dt_gui_dialog_add_help(GTK_DIALOG(dialog), "metadata_preferences");
  dt_gui_dialog_restore_size(GTK_DIALOG(dialog), "metadata");
  dt_gui_connect_key(dialog, dt_handle_dialog_enter, NULL);

  GtkListStore *store = gtk_list_store_new(DT_METADATA_PREF_NUM_COLS,
                                           G_TYPE_INT,      // key
                                           G_TYPE_STRING,   // xmp tag name
                                           G_TYPE_STRING,   // displayed name
                                           G_TYPE_BOOLEAN,  // visibility
                                           G_TYPE_BOOLEAN); // do not export

  d->liststore = store;
  GtkTreeModel *model = GTK_TREE_MODEL(store);
  GtkTreeIter iter;

  dt_pthread_mutex_lock(&darktable.metadata_threadsafe);
  for(GList *metadata_iter = dt_metadata_get_list(); metadata_iter; metadata_iter = metadata_iter->next)
  {
    dt_metadata_t *metadata = (dt_metadata_t *)metadata_iter->data;
    if(!metadata->internal)
    {
      gtk_list_store_insert_with_values(store, NULL, -1,
                         DT_METADATA_PREF_COL_KEY, metadata->key,
                         DT_METADATA_PREF_COL_TAGNAME, metadata->tagname,
                         DT_METADATA_PREF_COL_NAME, metadata->name,
                         DT_METADATA_PREF_COL_VISIBLE, metadata->visible,
                         DT_METADATA_PREF_COL_PRIVATE, metadata->priv,
                         -1);
    }
  }
  dt_pthread_mutex_unlock(&darktable.metadata_threadsafe);

  GtkWidget *view = gtk_tree_view_new_with_model(model);
  d->tree_view = GTK_TREE_VIEW(view);
  g_object_unref(model);
  GtkCellRenderer *renderer = gtk_cell_renderer_text_new();
  GtkTreeViewColumn *column = gtk_tree_view_column_new_with_attributes
    (_("XMP tag name"), renderer,
     "text", DT_METADATA_PREF_COL_TAGNAME, NULL);
  gtk_tree_view_column_set_expand(column, TRUE);
  gtk_tree_view_append_column(GTK_TREE_VIEW(view), column);
  renderer = gtk_cell_renderer_text_new();
  column = gtk_tree_view_column_new_with_attributes
    (_("display name"), renderer,
     "text", DT_METADATA_PREF_COL_NAME, NULL);
  g_object_set(renderer, "editable", TRUE, NULL);
  g_signal_connect(G_OBJECT(renderer), "edited", G_CALLBACK(_display_name_edited_callback), store);
  dt_gui_commit_on_focus_loss(renderer, &active_editable);
  gtk_tree_view_column_set_expand(column, TRUE);
  gtk_tree_view_append_column(GTK_TREE_VIEW(view), column);
  renderer = gtk_cell_renderer_toggle_new();
  g_signal_connect(renderer, "toggled", G_CALLBACK(_visible_toggled_callback), store);
  column = gtk_tree_view_column_new_with_attributes
    (_("visible"), renderer,
     "active", DT_METADATA_PREF_COL_VISIBLE, NULL);
  gtk_tree_view_append_column(GTK_TREE_VIEW(view), column);
  GtkTreePath *first = gtk_tree_path_new_first ();
  gtk_tree_view_set_cursor(GTK_TREE_VIEW(view), first, column, FALSE);
  gtk_tree_path_free(first);
  gtk_widget_set_tooltip_text(view,
                _("drag and drop one row at a time until you get the desired order"));

  // drag & drop
  gtk_tree_view_set_reorderable(GTK_TREE_VIEW(view), TRUE);
  g_signal_connect(G_OBJECT(model), "row-inserted", G_CALLBACK(_drag_data_inserted), d);

  GtkWidget *header = gtk_tree_view_column_get_button(column);
  gtk_widget_set_tooltip_text(header,
                _("tick if the corresponding metadata is of interest for you"
                "\nit will be visible from metadata editor, collection and import module"
                "\nit will be also exported"));
  renderer = gtk_cell_renderer_toggle_new();
  g_signal_connect(renderer, "toggled", G_CALLBACK(_private_toggled_callback), store);
  column = gtk_tree_view_column_new_with_attributes(_("private"), renderer,
                                                    "active", DT_METADATA_PREF_COL_PRIVATE, NULL);
  gtk_tree_view_append_column(GTK_TREE_VIEW(view), column);
  header = gtk_tree_view_column_get_button(column);
  gtk_widget_set_tooltip_text(header,
                _("tick if you want to keep this information private"
                  " (not exported with images)"));

  GtkWidget *w = dt_gui_scroll_wrap(view);
  gtk_widget_set_size_request(w, -1, DT_PIXEL_APPLY_DPI(100));
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(w),
                                 GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);

  GtkWidget *plus = dtgtk_button_new(dtgtk_cairo_paint_plus_simple, 0, NULL);
  gtk_widget_set_tooltip_text(plus, _("add metadata tags"));
  g_signal_connect(G_OBJECT(plus), "clicked", G_CALLBACK(_add_tag_button_clicked), (gpointer)d);

  GtkWidget *minus = dtgtk_button_new(dtgtk_cairo_paint_minus_simple, 0, NULL);
  gtk_widget_set_tooltip_text(minus, _("delete metadata tag"));
  g_signal_connect(G_OBJECT(minus), "clicked", G_CALLBACK(_delete_tag_button_clicked), (gpointer)d);
  d->delete_button = minus;

#ifdef GDK_WINDOWING_QUARTZ
  dt_osx_disallow_fullscreen(dialog);
#endif
  dt_gui_dialog_add(GTK_DIALOG(dialog), w, dt_gui_hbox(dt_gui_expand(dt_gui_align_right(minus)), plus));
  gtk_widget_show_all(dialog);

  d->needs_rebuild = FALSE;

  int res = gtk_dialog_run(GTK_DIALOG(dialog));

  if(res == GTK_RESPONSE_ACCEPT)
  {
    if(active_editable)
      gtk_cell_editable_editing_done(active_editable);

    // delete metadata
    gboolean confirm_delete = TRUE;

    if(d->metadata_to_delete)
    {
      // check for images with that metadata assigned
      const uint32_t count = dt_metadata_count_assigned(d->metadata_to_delete);

      if(count > 0)
      {
        confirm_delete = dt_gui_show_yes_no_dialog(
          _("delete metadata"), "",
          _("you are about to delete metadata which is currently assigned to images.\n"
            "the assignments will be removed."));
      }

      if(!confirm_delete)
        goto finish;

      dt_metadata_remove_keys(d->metadata_to_delete);

      dt_pthread_mutex_lock(&darktable.metadata_threadsafe);
      // remove the metadata from the variables substitution list
      for(GList *key_iter = d->metadata_to_delete; key_iter; key_iter = key_iter->next)
      {
        uint32_t keyid = GPOINTER_TO_INT(key_iter->data);
        dt_metadata_t *metadata = dt_metadata_get_metadata_by_keyid(keyid);
        if(metadata)
          dt_gtkentry_variables_remove_metadata(metadata);
      }

      // re-initialze the metadata list
      dt_metadata_init();
      dt_pthread_mutex_unlock(&darktable.metadata_threadsafe);

      g_list_free(d->metadata_to_delete);
      d->metadata_to_delete = NULL;

      d->needs_rebuild = TRUE;
    }

    // process the remaining list
    gboolean valid = gtk_tree_model_get_iter_first(model, &iter);
    uint32_t display_order = 0;

    dt_pthread_mutex_lock(&darktable.metadata_threadsafe);
    while(valid)
    {
      int32_t key = 0;
      gchar *tagname = NULL;
      gchar *name = NULL;
      gboolean visible = FALSE;
      gboolean private = FALSE;

      gtk_tree_model_get(model, &iter,
                         DT_METADATA_PREF_COL_KEY, &key,
                         DT_METADATA_PREF_COL_TAGNAME, &tagname,
                         DT_METADATA_PREF_COL_NAME, &name,
                         DT_METADATA_PREF_COL_VISIBLE, &visible,
                         DT_METADATA_PREF_COL_PRIVATE, &private,
                         -1);

      if(key == -1)
      {
        // new metadata entry
        dt_metadata_t *md = calloc(1, sizeof(dt_metadata_t));
        md->tagname = g_strdup(tagname);
        md->name = g_strdup(name);
        md->internal = FALSE;
        md->visible = visible;
        md->priv = private;
        md->display_order = display_order;
        dt_metadata_add_metadata(md);
        dt_gtkentry_variables_add_metadata(md);

        d->needs_rebuild = TRUE;
      }
      else
      {
        // update
        dt_metadata_update_metadata(&(dt_metadata_t){ .key = key,
                                                      .name = name,
                                                      .visible = visible,
                                                      .priv = private,
                                                      .display_order = display_order });

        dt_metadata_t *metadata = dt_metadata_get_metadata_by_keyid(key);
        g_free(metadata->name);
        metadata->name = g_strdup(name);
        metadata->visible = visible;
        metadata->priv = private;
        metadata->display_order = display_order;
      }

      g_free(tagname);
      g_free(name);
      display_order++;

      valid = gtk_tree_model_iter_next(model, &iter);
    }
    dt_metadata_sort();
    dt_pthread_mutex_unlock(&darktable.metadata_threadsafe);

    if(d->needs_rebuild)
      _fill_grid(self);
    _update_layout(self);

    DT_CONTROL_SIGNAL_RAISE(DT_SIGNAL_METADATA_CHANGED, DT_METADATA_SIGNAL_PREF_CHANGED);
  }

finish:
  gtk_widget_destroy(dialog);
}

void set_preferences(GMenu *menu, GActionGroup *action_group, dt_lib_module_t *self)
{
  GSimpleAction *action = g_simple_action_new("preferences", NULL);
  g_signal_connect(action, "activate", G_CALLBACK(_menuitem_preferences), self);
  g_action_map_add_action(G_ACTION_MAP(action_group), G_ACTION(action));
  g_menu_append(menu, _("preferences..."), "presets.preferences");
}

#define METADATA_HEIGHT_CONF "plugins/lighttable/metadata/windowheight"

// the scroller keeps the stored height as its size request until the user
// drags the grip to a new one; 0 means "grow with the content" and lets
// the dock scroll, the old panel behaviour
static void _apply_stored_height(GtkScrolledWindow *sw)
{
  const gint saved = dt_conf_get_int(METADATA_HEIGHT_CONF);

  if(saved > 0)
  {
    gtk_scrolled_window_set_propagate_natural_height(sw, FALSE);
    gint old = 0;
    gtk_widget_get_size_request(GTK_WIDGET(sw), NULL, &old);
    if(old != saved) gtk_widget_set_size_request(GTK_WIDGET(sw), -1, saved);
  }
  else
  {
    gtk_scrolled_window_set_propagate_natural_height(sw, TRUE);
    gint old = -1;
    gtk_widget_get_size_request(GTK_WIDGET(sw), NULL, &old);
    if(old != -1) gtk_widget_set_size_request(GTK_WIDGET(sw), -1, -1);
  }
}

static gboolean _panel_height_draw(GtkWidget *w, cairo_t *cr, gpointer user_data)
{
  (void)w;
  (void)cr;
  _apply_stored_height(GTK_SCROLLED_WINDOW(user_data));
  return FALSE;
}

typedef struct dt_meta_grip_t
{
  GtkScrolledWindow *sw;
  gboolean dragging;
  gboolean hover;
} dt_meta_grip_t;

static void _grip_set_hover(GtkWidget *w, dt_meta_grip_t *g, const gboolean hover)
{
  if(g->hover == hover) return;
  g->hover = hover;
  dt_gui_cursor_set(w, hover ? "ns-resize" : NULL, "meta-grip");
  gtk_widget_queue_draw(w);
}

// the grip is an invisible strip below the content, like the resize wrap's
// bottom band: hover paints the bar, a press on it drags the stored height
static void _grip_button_pressed(GtkGestureSingle *gesture, int n_press, double x,
                                 double y, gpointer user_data)
{
  (void)n_press;
  (void)x;
  (void)y;
  if(gtk_gesture_single_get_current_button(gesture) != GDK_BUTTON_PRIMARY) return;

  dt_meta_grip_t *g = user_data;
  dt_gui_claim(gesture);
  g->dragging = TRUE;
  _grip_set_hover(dt_gui_get_widget(gesture), g, TRUE);
}

static void _grip_button_released(GtkGestureSingle *gesture, int n_press, double x,
                                  double y, gpointer user_data)
{
  (void)gesture;
  (void)n_press;
  (void)x;
  (void)y;
  ((dt_meta_grip_t *)user_data)->dragging = FALSE;
}

static void _grip_drag_begin(GtkGestureDrag *drag, double x, double y, gpointer user_data)
{
  (void)drag;
  (void)x;
  (void)y;
  (void)user_data;
}

static void _grip_drag_end(GtkGestureDrag *drag, double x, double y, gpointer user_data)
{
  (void)drag;
  (void)x;
  (void)y;
  (void)user_data;
}

static void _grip_drag_update(GtkGestureDrag *drag, double x, double y, gpointer user_data)
{
  (void)x;
  (void)drag;
  dt_meta_grip_t *g = user_data;

  // absolute, like the resize wrap: the height follows the pointer against
  // the fixed panel top. y is relative to the grip, and the grip rides the
  // scroller's bottom edge, so the scroller's allocated height plus y
  // locates the pointer in panel coordinates; for a still pointer the two
  // motions cancel and the target stays put
  GtkAllocation alloc;
  gtk_widget_get_allocation(GTK_WIDGET(g->sw), &alloc);

  const gint pointer_top = alloc.height + (gint)y;
  const gint height =
      CLAMP(pointer_top + DT_RESIZE_HANDLE_SIZE / 2, 0, DT_PIXEL_APPLY_DPI(1000));
  if(dt_conf_get_int(METADATA_HEIGHT_CONF) == height) return;

  dt_conf_set_int(METADATA_HEIGHT_CONF, height);
  _apply_stored_height(g->sw);
}

static void _grip_motion(GtkEventControllerMotion *controller, double x, double y,
                         gpointer user_data)
{
  (void)x;
  (void)y;
  (void)controller;
  (void)user_data;
}

static void _grip_enter(GtkEventControllerMotion *controller, double x, double y,
                        gpointer user_data)
{
  (void)x;
  (void)y;
  (void)controller;
  dt_meta_grip_t *g = user_data;
  if(!g->dragging) _grip_set_hover(dt_gui_get_widget(controller), g, TRUE);
}

static void _grip_leave(GtkEventControllerMotion *controller, gpointer user_data)
{
  (void)controller;
  dt_meta_grip_t *g = user_data;
  if(!g->dragging) _grip_set_hover(dt_gui_get_widget(controller), g, FALSE);
}

static gboolean _grip_draw(GtkWidget *w, cairo_t *cr, gpointer user_data)
{
  (void)w;
  dt_meta_grip_t *g = user_data;
  if(!g->hover) return FALSE;

  GtkAllocation allocation;
  gtk_widget_get_allocation(w, &allocation);

  gdk_cairo_set_source_rgba(cr, g->dragging
                                ? &darktable.bauhaus->color_fg_hover
                                : &darktable.bauhaus->color_fg_insensitive);
  cairo_move_to(cr, allocation.width / 8 * 3, allocation.height / 2.0);
  cairo_line_to(cr, allocation.width / 8 * 5, allocation.height / 2.0);
  cairo_set_line_width(cr, DT_RESIZE_HANDLE_SIZE / 2);
  cairo_stroke(cr);

  return FALSE;
}

void gui_init(dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = calloc(1, sizeof(dt_lib_metadata_t));
  self->data = (void *)d;

  d->metadata_texts = g_hash_table_new(NULL, NULL);
  d->metadata_counts = g_hash_table_new(NULL, NULL);
  d->metadata_to_delete = NULL;

  GtkWidget *grid = gtk_grid_new();
  d->grid = grid;
  gtk_widget_set_name(grid, "dt-metadata-grid");
  gtk_grid_set_row_spacing(GTK_GRID(grid), DT_PIXEL_APPLY_DPI(0));
  gtk_grid_set_column_spacing(GTK_GRID(grid), DT_PIXEL_APPLY_DPI(10));

  d->apply_button = dt_action_button_new(self, N_("apply"), _apply_button_clicked, self,
                                         _("write metadata for selected images"), 0, 0);
  d->cancel_button = dt_action_button_new(self, N_("cancel"), _cancel_button_clicked, self,
                                         _("ignore changed metadata"), 0, 0);
  d->button_box = dt_gui_hbox(d->apply_button, d->cancel_button);
  // the content scrolls inside the panel and the height the user sets sticks
  // until the grip moves it; the grid sits start-aligned in its box so the
  // viewport's surplus stays empty space below the rows instead of
  // stretching every entry. the shared resize wrap was tried first: its
  // per-draw rounding and clamp against wrapping content turns these rows
  // into a layout feedback loop
  GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_pack_start(GTK_BOX(content), grid, FALSE, FALSE, 0);
  // a lone non-expanding child sits wherever the box's surplus policy puts
  // it, which centred the rows; an expanding spacer takes the surplus so
  // the rows stay at the top and the empty space lands below them
  GtkWidget *spacer = gtk_drawing_area_new();
  gtk_box_pack_start(GTK_BOX(content), spacer, TRUE, TRUE, 0);
  gtk_widget_set_valign(grid, GTK_ALIGN_START);
  gtk_widget_set_valign(content, GTK_ALIGN_START);
  GtkWidget *scroller = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller),
                                 GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_container_add(GTK_CONTAINER(scroller), content);
  g_signal_connect(G_OBJECT(content), "draw", G_CALLBACK(_panel_height_draw), scroller);

  GtkWidget *grip = gtk_event_box_new();
  gtk_widget_set_size_request(grip, -1, DT_PIXEL_APPLY_DPI(10));
  dt_meta_grip_t *grip_data = g_new0(dt_meta_grip_t, 1);
  grip_data->sw = GTK_SCROLLED_WINDOW(scroller);
  g_object_set_data_full(G_OBJECT(grip), "meta-grip", grip_data, g_free);
  dt_gui_connect_click(grip, _grip_button_pressed, _grip_button_released, grip_data);
  dt_gui_connect_drag(grip, _grip_drag_begin, _grip_drag_end, _grip_drag_update,
                      grip_data);
  dt_gui_connect_motion(grip, _grip_motion, _grip_enter, _grip_leave, grip_data);
  g_signal_connect(G_OBJECT(grip), "draw", G_CALLBACK(_grip_draw), grip_data);

  self->widget = dt_gui_vbox(scroller, grip, d->button_box);
  _fill_grid(self);

  /* lets signup for mouse over image change signals */
  DT_CONTROL_SIGNAL_HANDLE(DT_SIGNAL_MOUSE_OVER_IMAGE_CHANGE, _image_selection_changed_callback);
  DT_CONTROL_SIGNAL_HANDLE(DT_SIGNAL_METADATA_CHANGED, _metadata_changed_callback);

  // and 2 other interesting signals:
  DT_CONTROL_SIGNAL_HANDLE(DT_SIGNAL_SELECTION_CHANGED, _image_selection_changed_callback);
  DT_CONTROL_SIGNAL_HANDLE(DT_SIGNAL_COLLECTION_CHANGED, _collection_updated_callback);

  gtk_widget_show_all(d->grid);
  gtk_widget_set_no_show_all(d->grid, TRUE);
  _update_layout(self);
}

void gui_cleanup(dt_lib_module_t *self)
{
  dt_lib_metadata_t *d = self->data;

  // text_orig and row_value carry destroy notifies; the widgets free them
  // on finalization, freeing them here by hand would double-free

  g_list_free_full(d->setting_names, g_free);
  g_list_free(d->last_act_on);
  g_hash_table_foreach(d->metadata_texts, _free_list_entry, NULL);
  g_hash_table_destroy(d->metadata_texts);
  g_hash_table_destroy(d->metadata_counts);
  free(self->data);
  self->data = NULL;
}

static void add_rights_preset(dt_lib_module_t *self, char *name, char *string)
{
  const char *tagname = "Xmp.dc.rights";
  const uint32_t tagname_len = strlen(tagname) + 1;
  const uint32_t string_len = strlen(string) + 1;

  const unsigned int params_size = tagname_len + string_len;

  char *params = calloc(sizeof(char), params_size);
  if(params)
  {
    size_t pos = 0;
    memcpy(params + pos, tagname, tagname_len);
    pos += tagname_len;
    memcpy(params + pos, string, string_len);
    dt_lib_presets_add(name, self->plugin_name, self->version(),
                       params, params_size, TRUE, 0);
    free(params);
  }
}

void init_presets(dt_lib_module_t *self)
{
  add_rights_preset(self, _("CC BY"),
                    _("Creative Commons Attribution (CC BY)"));
  add_rights_preset(self, _("CC BY-SA"),
                    _("Creative Commons Attribution-ShareAlike (CC BY-SA)"));
  add_rights_preset(self, _("CC BY-ND"),
                    _("Creative Commons Attribution-NoDerivs (CC BY-ND)"));
  add_rights_preset(self, _("CC BY-NC"),
                    _("Creative Commons Attribution-NonCommercial (CC BY-NC)"));
  add_rights_preset(self, _("CC BY-NC-SA"),
                    _("Creative Commons Attribution-NonCommercial-ShareAlike (CC BY-NC-SA)"));
  add_rights_preset(self, _("CC BY-NC-ND"),
                    _("Creative Commons Attribution-NonCommercial-NoDerivs (CC BY-NC-ND)"));
  add_rights_preset(self, _("all rights reserved"),
                    _("all rights reserved"));
}

static size_t _build_tag(char *buf,
                         const char *tagname,
                         const char **tagname_ptr,
                         size_t *tagname_len_ptr,
                         const char **text_ptr,
                         size_t *text_len_ptr)
{
  *tagname_ptr = tagname;
  *tagname_len_ptr = strlen(tagname) + 1;
  *text_ptr = buf;
  *text_len_ptr = strlen(buf) + 1;
  return *text_len_ptr;
}

void *legacy_params(dt_lib_module_t *self,
                    const void *const old_params,
                    const size_t old_params_size,
                    const int old_version,
                    int *new_version,
                    size_t *new_size)
{
  if(old_version == 1)
  {
    const size_t new_params_size = old_params_size + 1;
    char *new_params = calloc(sizeof(char), new_params_size);

    const char *buf = (const char *)old_params;

    enum dt_metadata_v1_t
    {
      DT_METADATA_XMP_DC_CREATOR_V1,
      DT_METADATA_XMP_DC_PUBLISHER_V1,
      DT_METADATA_XMP_DC_TITLE_V1,
      DT_METADATA_XMP_DC_DESCRIPTION_V1,
      DT_METADATA_XMP_DC_RIGHTS_V1,
      DT_METADATA_XMP_ACDSEE_NOTES_V1,
      DT_METADATA_XMP_VERSION_NAME_V1,
      DT_METADATA_XMP_IMAGE_ID_V1,
      DT_METADATA_XMP_PRESERVED_FILENAME_V1,
      DT_METADATA_NUMBER_V1
    };


    // <title>\0<description>\0<rights>\0<creator>\0<publisher>
    const char *metadata[DT_METADATA_NUMBER_V1];
    size_t metadata_len[DT_METADATA_NUMBER_V1];
    for(unsigned int i = 0; i < DT_METADATA_NUMBER_V1; i++)
    {
      metadata[i] = buf;
      if(!metadata[i])
      {
        free(new_params);
        return NULL;
      }
      metadata_len[i] = strlen(metadata[i]) + 1;
      buf += metadata_len[i];
    }

    // <creator>\0<publisher>\0<title>\0<description>\0<rights>
    size_t pos = 0;
    memcpy(new_params + pos, metadata[3], metadata_len[3]);
    pos += metadata_len[3];
    memcpy(new_params + pos, metadata[4], metadata_len[4]);
    pos += metadata_len[4];
    memcpy(new_params + pos, metadata[0], metadata_len[0]);
    pos += metadata_len[0];
    memcpy(new_params + pos, metadata[1], metadata_len[1]);
    pos += metadata_len[1];
    memcpy(new_params + pos, metadata[2], metadata_len[2]);

    *new_size = new_params_size;
    *new_version = 2;
    return new_params;
  }
  else if(old_version == 2)
  {
    const size_t new_params_size = old_params_size + 1;
    char *new_params = calloc(sizeof(char), new_params_size);

    memcpy(new_params, old_params, old_params_size);

    *new_size = new_params_size;
    *new_version = 3;
    return new_params;
  }
  else if(old_version == 3)
  {
    const size_t new_params_size = old_params_size + 1;
    char *new_params = calloc(sizeof(char), new_params_size);

    memcpy(new_params, old_params, old_params_size);

    *new_size = new_params_size;
    *new_version = 4;
    return new_params;
  }
  else if(old_version == 4)
  {
    enum dt_metadata_v4_t
    {
      DT_METADATA_XMP_DC_CREATOR_V4,
      DT_METADATA_XMP_DC_PUBLISHER_V4,
      DT_METADATA_XMP_DC_TITLE_V4,
      DT_METADATA_XMP_DC_DESCRIPTION_V4,
      DT_METADATA_XMP_DC_RIGHTS_V4,
      DT_METADATA_XMP_ACDSEE_NOTES_V4,
      DT_METADATA_XMP_VERSION_NAME_V4,
      DT_METADATA_XMP_IMAGE_ID_V4,
      DT_METADATA_XMP_PRESERVED_FILENAME_V4,
      DT_METADATA_NUMBER_V4
    };

    // new format:
    // <tagname>\0<tagvalue>\0<tagname>\0</tagvalue>\0 ...
    const char **metadata_tagnames = calloc(DT_METADATA_NUMBER_V4, sizeof(char *));
    size_t *metadata_tagname_len = calloc(DT_METADATA_NUMBER_V4, sizeof(size_t));
    const char **metadata_texts = calloc(DT_METADATA_NUMBER_V4, sizeof(char *));
    size_t *metadata_len = calloc(DT_METADATA_NUMBER_V4, sizeof(size_t));

    char *buf = (char *)old_params;
    int i = 0;

    // creator
    if(strlen(buf) > 0)
    {
      buf += _build_tag(buf,
                        "Xmp.dc.creator",
                        &metadata_tagnames[i],
                        &metadata_tagname_len[i],
                        &metadata_texts[i],
                        &metadata_len[i]);
      i++;
    }
    else
      buf++;

    // publisher
    if(strlen(buf) > 0)
    {
      buf += _build_tag(buf,
                        "Xmp.dc.publisher",
                        &metadata_tagnames[i],
                        &metadata_tagname_len[i],
                        &metadata_texts[i],
                        &metadata_len[i]);
      i++;
    }
    else
      buf++;

    // title
    if(strlen(buf) > 0)
    {
      buf += _build_tag(buf,
                        "Xmp.dc.title",
                        &metadata_tagnames[i],
                        &metadata_tagname_len[i],
                        &metadata_texts[i],
                        &metadata_len[i]);
      i++;
    }
    else
      buf++;

    // description
    if(strlen(buf) > 0)
    {
      buf += _build_tag(buf,
                        "Xmp.dc.description",
                        &metadata_tagnames[i],
                        &metadata_tagname_len[i],
                        &metadata_texts[i],
                        &metadata_len[i]);
      i++;
    }
    else
      buf++;

    // rights
    if(strlen(buf) > 0)
    {
      buf += _build_tag(buf,
                        "Xmp.dc.rights",
                        &metadata_tagnames[i],
                        &metadata_tagname_len[i],
                        &metadata_texts[i],
                        &metadata_len[i]);
      i++;
    }
    else
      buf++;

    // notes
    if(strlen(buf) > 0)
    {
      buf += _build_tag(buf,
                        "Xmp.acdsee.notes",
                        &metadata_tagnames[i],
                        &metadata_tagname_len[i],
                        &metadata_texts[i],
                        &metadata_len[i]);
      i++;
    }
    else
      buf++;

    // version name
    if(strlen(buf) > 0)
    {
      buf += _build_tag(buf,
                        "Xmp.darktable.version_name",
                        &metadata_tagnames[i],
                        &metadata_tagname_len[i],
                        &metadata_texts[i],
                        &metadata_len[i]);
      i++;
    }
    else
      buf++;

    // preserved filename
    if(strlen(buf) > 0)
    {
      buf += _build_tag(buf,
                        "Xmp.xmpMM.PreservedFileName",
                        &metadata_tagnames[i],
                        &metadata_tagname_len[i],
                        &metadata_texts[i],
                        &metadata_len[i]);
      i++;
    }
    else
      buf++;

    // calculate new buffer size
    size_t new_params_size = 0;
    for(int j = 0; j < i; j++)
      new_params_size += metadata_tagname_len[j] + metadata_len[j];

    char *new_params = calloc(sizeof(char), new_params_size);

    size_t pos = 0;
    for(int j = 0; j < i; j++)
    {
      memcpy(new_params + pos, metadata_tagnames[j], metadata_tagname_len[j]);
      pos += metadata_tagname_len[j];
      memcpy(new_params + pos, metadata_texts[j], metadata_len[j]);
      pos += metadata_len[j];
    }

    free(metadata_tagname_len);
    free(metadata_tagnames);
    free(metadata_texts);
    free(metadata_len);

    *new_size = new_params_size;
    *new_version = 5;
    return new_params;
  }
  return NULL;
}

void *get_params(dt_lib_module_t *self, int *size)
{
  *size = 0;

  dt_pthread_mutex_lock(&darktable.metadata_threadsafe);
  const int metadata_nb = g_list_length(dt_metadata_get_list());

  char **metadata_tagnames = calloc(metadata_nb, sizeof(char *));
  int32_t *metadata_tagname_len = calloc(metadata_nb, sizeof(int32_t));
  char **metadata_texts = calloc(metadata_nb, sizeof(char *));
  int32_t *metadata_len = calloc(metadata_nb, sizeof(int32_t));

  int i = 0;
  for(GList *iter = dt_metadata_get_list(); iter; iter = iter->next)
  {
    dt_metadata_t *metadata = (dt_metadata_t *)iter->data;

    if(metadata->internal)
      continue;

    GtkTextView *textview = _get_textview_by_key(metadata->key, self);
    // a key without a rendered row (panel not filled yet, grid mid-rebuild)
    // has nothing to persist; the lookup would hand NULL to the buffer calls
    if(!textview) continue;
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(textview);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    gchar *tagtext = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    if(*tagtext != '\0')
    {
      const gchar *tagname = g_object_get_data(G_OBJECT(textview), "tagname");
      metadata_tagnames[i] = g_strdup(tagname);
      metadata_tagname_len[i] = strlen(metadata_tagnames[i]) + 1;
      metadata_texts[i] = tagtext;
      metadata_len[i] = strlen(metadata_texts[i]) + 1;
      *size = *size + metadata_tagname_len[i] + metadata_len[i];
      i++;
    }
    else
      g_free(tagtext);
  }
  dt_pthread_mutex_unlock(&darktable.metadata_threadsafe);

  char *params = malloc(*size);
  int pos = 0;

  for(int j = 0; j < i; j++)
  {
    memcpy(params + pos, metadata_tagnames[j], metadata_tagname_len[j]);
    pos += metadata_tagname_len[j];
    memcpy(params + pos, metadata_texts[j], metadata_len[j]);
    pos += metadata_len[j];
    g_free(metadata_texts[j]);
  }

  free(metadata_tagname_len);
  free(metadata_tagnames);
  free(metadata_texts);
  free(metadata_len);

  g_assert(pos == *size);

  return params;
}

// WARNING: also change src/libs/import.c when changing this!
int set_params(dt_lib_module_t *self,
               const void *params, int size)
{
  if(!params) return 1;
  dt_lib_metadata_t *d = self->data;

  dt_pthread_mutex_lock(&darktable.metadata_threadsafe);
  const int metadata_nb = g_list_length(dt_metadata_get_list());
  dt_pthread_mutex_unlock(&darktable.metadata_threadsafe);

  char **metadata_tagnames = calloc(metadata_nb, sizeof(char *));
  int32_t *metadata_tagname_len = calloc(metadata_nb, sizeof(int32_t));
  char **metadata_texts = calloc(metadata_nb, sizeof(char *));
  int32_t *metadata_len = calloc(metadata_nb, sizeof(int32_t));

  char *buf = (char *)params;
  size_t pos = 0;

  int i = 0;
  while(pos < size)
  {
    char *tagname = buf + pos;
    pos += strlen(tagname) + 1;
    char *text = buf + pos;
    pos += strlen(text) + 1;

    metadata_tagnames[i] = tagname;
    metadata_tagname_len[i] = strlen(tagname) + 1;
    metadata_texts[i] = text;
    metadata_len[i] = strlen(text) + 1;
    i++;
  }

  if(pos != size)
  {
    free(metadata_tagname_len);
    free(metadata_tagnames);
    free(metadata_texts);
    free(metadata_len);
    return 1;
  }

  GList *key_value = NULL;

  for(unsigned int j = 0; j < i; j++)
  {
    _append_kv(&key_value, metadata_tagnames[j], metadata_texts[j]);
  }

  free(metadata_tagname_len);
  free(metadata_tagnames);
  free(metadata_texts);
  free(metadata_len);

  GList *imgs = dt_act_on_get_images(FALSE, TRUE, FALSE);
  dt_metadata_set_list(imgs, key_value, TRUE);

  g_list_free(key_value);

  DT_CONTROL_SIGNAL_RAISE(DT_SIGNAL_MOUSE_OVER_IMAGE_CHANGE);
  dt_image_synch_xmps(imgs);
  g_list_free(imgs);
  // force the ui refresh to update the info from preset
  g_list_free(d->last_act_on);
  d->last_act_on = NULL;
  dt_lib_gui_queue_update(self);
  return 0;
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
