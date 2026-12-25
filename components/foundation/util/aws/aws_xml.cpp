#include "aws_xml.h"

#include <sstream>
#include <string_view>

#include "util/aws/aws_api.h"

namespace Aws::Xml {

pugi::xml_node NewRequest(
    pugi::xml_document& document, const char* rootName, const char* xmlNamespace) {
    pugi::xml_node declaration = document.append_child(pugi::node_declaration);
    declaration.append_attribute("version") = "1.0";
    declaration.append_attribute("encoding") = "UTF-8";
    pugi::xml_node root = document.append_child(rootName);
    root.append_attribute("xmlns") = xmlNamespace;
    return root;
}

void AddText(pugi::xml_node parent, const char* name, const std::string& text) {
    parent.append_child(name).text().set(text.c_str());
}

void AddTextUnlessEmpty(pugi::xml_node parent, const char* name, const std::string& text) {
    if (!text.empty()) {
        AddText(parent, name, text);
    }
}

std::string TextOf(const pugi::xml_document& document) {
    std::ostringstream text;
    document.save(text, "", pugi::format_raw, pugi::encoding_utf8);
    return text.str();
}

pugi::xml_node Load(pugi::xml_document& document, const Http::HttpResponse& response,
    const char* rootName) {
    if (!document.load_buffer(response.body.data(), response.body.size()) ||
        std::string_view(document.document_element().name()) != rootName) {
        throw AwsError(AwsError::Kind::Unavailable, response.statusCode, "BadResponse",
            "AWS's answer isn't a " + std::string(rootName));
    }
    return document.document_element();
}

bool IsTrue(const pugi::xml_node& parent, const char* name) {
    return std::string_view(parent.child_value(name)) == "true";
}

}  // namespace Aws::Xml
