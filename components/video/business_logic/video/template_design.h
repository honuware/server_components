#pragma once

#include <cstddef>
#include <set>
#include <string>

#include "util/json_value.h"

namespace Video {

// The JSON of a video template's design (a "brand kit"), version 1. Everything
// but `version` may be left out, and a field this doesn't know is kept as it is,
// so a newer program can add one. A field it does know must have the right type.
//
//   version      1
//   size         {width, height}: whole pixels, 16 to 7680
//   length_ms    how long it lasts, 0 to 600000
//   source       "painted" (the default) or "clip", a finished clip
//   clip         for source "clip": a site asset's name
//   sting        a sound to play with it: a site asset's name
//   background   {type: "none" | "color" | "gradient" | "image" | "clip",
//                 color, colors: [color, ...], angle: degrees, asset}
//   logo         {asset, box}
//   fonts        {any name: font family}
//   colors       {any name: color}
//   text_blocks  [{field, box, align: "left" | "center" | "right", font, color,
//                 max_size, min_size, max_lines}]
//   motion       [{type: "fade" | "slide" | "hold", start_ms, duration_ms}]
//
// A box is {x, y, width, height}, in the same units as size. A color is
// "#RRGGBB" or "#RRGGBBAA"; a text block's `color` and `font` may instead be
// a name from `colors` or `fonts`.
inline constexpr int64_t kTemplateDesignVersion = 1;
// Of the design as text, in bytes.
inline constexpr size_t kMaxTemplateDesignSize = 64 * 1024;

struct TemplateDesignCheck {
    // Empty when the design is good; otherwise what to tell the person.
    std::string problem;
    // The site assets it names. Whether they exist is the caller's question.
    std::set<std::string> assets;
};

TemplateDesignCheck CheckTemplateDesign(const Json::Value& design);

}  // namespace Video
