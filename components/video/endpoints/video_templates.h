#pragma once

// The routes for a site's video templates (intros, outros and so on). Every one
// answers 401 signed out and 403 to anyone who is neither an admin nor a holder
// of manage_videos.
//
//   GET /api/video_templates
//     {"items": [{id, name, kind, design, is_default, assets, created_at,
//     updated_at}]}, by kind and then name. `kind` is "intro", "outro",
//     "lower_third", "callout" or "section_title"; `design` is the JSON described
//     in business_logic/video/template_design.h; `assets` are site_assets names.
//   POST /api/video_template_save {id, name, kind, design, is_default, assets}
//     -> {id}. No id adds one; with one it replaces the template whole. The
//     default takes the mark from the kind's old one. `assets` may be left out:
//     the ones the design names are added anyway. 400 naming the field when
//     something is wrong, a file the site doesn't have included; 404 for an
//     unknown id.
//   POST /api/video_template_delete {id} -> {id}
namespace Endpoints {

void RegisterVideoTemplateRoutes();

}  // namespace Endpoints
