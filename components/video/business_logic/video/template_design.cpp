#include "business_logic/video/template_design.h"

#include <initializer_list>
#include <optional>
#include <string_view>

#include "business_logic/video/text_rules.h"

namespace Video {

namespace {

bool IsColor(std::string_view text) {
    return (text.size() == 7 || text.size() == 9) && text[0] == '#'
        && text.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string_view::npos;
}

// Walks a design and keeps the first thing wrong with it.
class DesignChecker {
public:
    explicit DesignChecker(TemplateDesignCheck& check) : check_(check) {}

    void Check(const Json::Value& design) {
        if (!design.HasChildren()) {
            Fail("The design must be a JSON object.");
            return;
        }
        const std::optional<double> version = Number(design, "", "version");
        if (Failed()) {
            return;
        }
        if (version != static_cast<double>(kTemplateDesignVersion)) {
            Fail("design.version must be 1.");
            return;
        }
        if (const Json::Value* size = Object(design, "", "size")) {
            WholeNumber(*size, "size.", "width", 16, 7680, true);
            WholeNumber(*size, "size.", "height", 16, 7680, true);
        }
        WholeNumber(design, "", "length_ms", 0, 600000);
        OneOf(design, "", "source", { "painted", "clip" });
        Asset(design, "", "clip");
        Asset(design, "", "sting");
        if (const Json::Value* background = Object(design, "", "background")) {
            OneOf(*background, "background.", "type",
                { "none", "color", "gradient", "image", "clip" });
            Color(*background, "background.", "color");
            if (const Json::JsonArray* colors = Array(*background, "background.", "colors")) {
                for (const Json::Value& color : *colors) {
                    if (!color.Is<std::string>() || !IsColor(color.Get<std::string>())) {
                        Fail("design.background.colors must hold colors like #1A2B3C.");
                    }
                }
            }
            Number(*background, "background.", "angle");
            Asset(*background, "background.", "asset");
        }
        if (const Json::Value* logo = Object(design, "", "logo")) {
            Asset(*logo, "logo.", "asset");
            Box(*logo, "logo.");
        }
        if (const Json::Value* fonts = Object(design, "", "fonts")) {
            for (const auto& font : fonts->GetChildren()) {
                if (!font.second.Is<std::string>()) {
                    Fail("design.fonts must map names to font families.");
                }
            }
        }
        if (const Json::Value* colors = Object(design, "", "colors")) {
            for (const auto& color : colors->GetChildren()) {
                Color(*colors, "colors.", color.first);
            }
        }
        Each(design, "text_blocks", [&](const Json::Value& block, const std::string& path) {
            if (!Text(block, path, "field")) {
                Fail("design." + path + "field is required.");
            }
            Box(block, path);
            OneOf(block, path, "align", { "left", "center", "right" });
            Text(block, path, "font");
            Text(block, path, "color");
            WholeNumber(block, path, "max_lines", 1, 100);
            const std::optional<double> largest = Positive(block, path, "max_size");
            const std::optional<double> smallest = Positive(block, path, "min_size");
            if (largest.has_value() && smallest.has_value() && *smallest > *largest) {
                Fail("design." + path + "min_size can't be more than max_size.");
            }
        });
        Each(design, "motion", [&](const Json::Value& step, const std::string& path) {
            OneOf(step, path, "type", { "fade", "slide", "hold" });
            WholeNumber(step, path, "start_ms", 0, 600000);
            WholeNumber(step, path, "duration_ms", 0, 600000);
        });
    }

private:
    bool Failed() const { return !check_.problem.empty(); }

    void Fail(const std::string& problem) {
        if (!Failed()) {
            check_.problem = problem;
        }
    }

    // The field, or nothing when it's missing or null.
    static const Json::Value* Find(const Json::Value& parent, const std::string& name) {
        const Json::Value* field = nullptr;
        return parent.HasChild(name, &field) && !field->IsNull() ? field : nullptr;
    }

    const Json::Value* Object(
        const Json::Value& parent, const std::string& path, const std::string& name) {
        const Json::Value* field = Find(parent, name);
        if (field != nullptr && !field->HasChildren()) {
            Fail("design." + path + name + " must be an object.");
            return nullptr;
        }
        return field;
    }

    const Json::JsonArray* Array(
        const Json::Value& parent, const std::string& path, const std::string& name) {
        const Json::Value* field = Find(parent, name);
        if (field != nullptr && !field->IsArray()) {
            Fail("design." + path + name + " must be a list.");
            return nullptr;
        }
        return field == nullptr ? nullptr : &field->GetArray();
    }

    template <class CheckOne>
    void Each(const Json::Value& design, const std::string& name, const CheckOne& checkOne) {
        const Json::JsonArray* items = Array(design, "", name);
        if (items == nullptr) {
            return;
        }
        for (size_t i = 0; i < items->size(); ++i) {
            const std::string path = name + "[" + std::to_string(i) + "]";
            if (!(*items)[i].HasChildren()) {
                Fail("design." + path + " must be an object.");
                return;
            }
            checkOne((*items)[i], path + ".");
        }
    }

    std::optional<std::string> Text(
        const Json::Value& parent, const std::string& path, const std::string& name) {
        const Json::Value* field = Find(parent, name);
        if (field == nullptr) {
            return std::nullopt;
        }
        if (!field->Is<std::string>()) {
            Fail("design." + path + name + " must be text.");
            return std::nullopt;
        }
        return field->Get<std::string>();
    }

    void OneOf(
        const Json::Value& parent, const std::string& path, const std::string& name,
        std::initializer_list<std::string_view> allowed) {
        const std::optional<std::string> text = Text(parent, path, name);
        if (!text.has_value()) {
            return;
        }
        std::string list;
        for (std::string_view word : allowed) {
            if (*text == word) {
                return;
            }
            list += (list.empty() ? "" : ", ") + std::string(word);
        }
        Fail("design." + path + name + " must be one of: " + list + ".");
    }

    void Color(const Json::Value& parent, const std::string& path, const std::string& name) {
        const std::optional<std::string> text = Text(parent, path, name);
        if (text.has_value() && !IsColor(*text)) {
            Fail("design." + path + name + " must be a color like #1A2B3C.");
        }
    }

    void Asset(const Json::Value& parent, const std::string& path, const std::string& name) {
        const std::optional<std::string> text = Text(parent, path, name);
        if (text.has_value() && !text->empty()) {
            check_.assets.insert(*text);
        }
    }

    std::optional<double> Number(
        const Json::Value& parent, const std::string& path, const std::string& name) {
        const Json::Value* field = Find(parent, name);
        if (field == nullptr) {
            return std::nullopt;
        }
        if (field->Is<int64_t>()) {
            return static_cast<double>(field->Get<int64_t>());
        }
        if (field->Is<double>()) {
            return field->Get<double>();
        }
        Fail("design." + path + name + " must be a number.");
        return std::nullopt;
    }

    std::optional<double> Positive(
        const Json::Value& parent, const std::string& path, const std::string& name) {
        const std::optional<double> number = Number(parent, path, name);
        if (number.has_value() && !(*number > 0)) {
            Fail("design." + path + name + " must be more than 0.");
        }
        return number;
    }

    void WholeNumber(
        const Json::Value& parent, const std::string& path, const std::string& name,
        int64_t least, int64_t most, bool required = false) {
        const Json::Value* field = Find(parent, name);
        if (field == nullptr && !required) {
            return;
        }
        if (field == nullptr || !field->Is<int64_t>()
            || field->Get<int64_t>() < least || field->Get<int64_t>() > most) {
            Fail("design." + path + name + " must be a whole number from "
                + std::to_string(least) + " to " + std::to_string(most) + ".");
        }
    }

    void Box(const Json::Value& parent, const std::string& path) {
        const Json::Value* box = Object(parent, path, "box");
        if (box == nullptr) {
            return;
        }
        const std::string inside = path + "box.";
        for (const char* name : { "x", "y", "width", "height" }) {
            if (Find(*box, name) == nullptr) {
                Fail("design." + inside + name + " is required.");
            }
        }
        Number(*box, inside, "x");
        Number(*box, inside, "y");
        Positive(*box, inside, "width");
        Positive(*box, inside, "height");
    }

    TemplateDesignCheck& check_;
};

}  // namespace

TemplateDesignCheck CheckTemplateDesign(const Json::Value& design) {
    TemplateDesignCheck check;
    const std::string text = design.ToString();
    if (text.size() > kMaxTemplateDesignSize) {
        check.problem = "The design is too big: 64 KB at most.";
        return check;
    }
    if (CheckText(text, kMaxTemplateDesignSize, LineBreaks::Refused) != TextProblem::None) {
        check.problem = "The design has a character that can't be saved.";
        return check;
    }
    DesignChecker(check).Check(design);
    return check;
}

}  // namespace Video
