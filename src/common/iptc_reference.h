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

#ifndef IPTC_REFERENCE_H
#define IPTC_REFERENCE_H

#include <glib.h>

G_BEGIN_DECLS

/** a property (top level or struct member) of the IPTC Photo Metadata
 * standard, as parsed from the technical reference json; all fields
 * may be NULL */
typedef struct dt_ipmd_data_t
{
  gchar *id;          // key in the json, e.g. "creatorContactInfo" or "city"
  gchar *name;
  gchar *label;
  gchar *helptext;
  gchar *usernotes;
  gchar *ipmdschema;
  gchar *sortorder;
  gchar *datatype;
  gchar *dataformat;  // for structs: the name of the structure definition
  gchar *propoccurrence;
  gchar *isrequired;
  gchar *xmpid;       // e.g. "Iptc4xmpCore:CreatorContactInfo"
} dt_ipmd_data_t;

/** load the technical reference json from the data dir.
 *  called once, cached afterwards; returns FALSE (and resets, so the next
 *  call retries) if the file is missing or has an unexpected structure.
 *  https://iptc.org/std/photometadata/documentation/techreference/ */
gboolean dt_iptc_reference_ensure_loaded(void);

/** top level properties keyed by ipmdid, or NULL if not loaded */
GHashTable *dt_iptc_reference_tops(void);
/** a top level property by ipmdid, or NULL */
const dt_ipmd_data_t *dt_iptc_reference_top(const char *ipmdid);
/** all structure definitions keyed by structure name, or NULL if not loaded */
GHashTable *dt_iptc_reference_structures(void);
/** the members of a structure keyed by member id, or NULL if unknown */
GHashTable *dt_iptc_reference_struct(const char *struct_name);
/** the ipmdid for an unprefixed tag name such as "CreditSource", or NULL */
const char *dt_iptc_reference_ipmdid(const char *unprefixed_tagname);

/** what an exiv2 tagname refers to in the reference */
typedef struct dt_ipmd_tag_info_t
{
  const dt_ipmd_data_t *top;     // the property; for a struct member the top entry of its struct
  const dt_ipmd_data_t *member;  // the struct member, or NULL for a plain property
} dt_ipmd_tag_info_t;

/** map an exiv2 tagname to the reference. understands the plain
 * "Iptc.Iptc4XmpCore.CreditSource,XmpText" form and the nested member form
 * "Xmp.iptc.CreatorContactInfo/Iptc4xmpCore:CiAdrCity,XmpText".
 *  FALSE if the reference is not loaded or the tagname is not a known
 *  IPTC XMP tag. */
gboolean dt_ipmd_tag_lookup(const char *tagname, dt_ipmd_tag_info_t *info);

G_END_DECLS

#endif // IPTC_REFERENCE_H

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
