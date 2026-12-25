#pragma once

#include <string>

#include <pugixml.hpp>

#include "util/http/http_client.h"

// What the CloudFront and Route 53 clients share to write and read XML. Only
// their .cpp files include it: pugixml isn't on anybody else's include path.
namespace Aws::Xml {

// An empty request document: its root element, in `xmlNamespace`.
pugi::xml_node NewRequest(
    pugi::xml_document& document, const char* rootName, const char* xmlNamespace);

void AddText(pugi::xml_node parent, const char* name, const std::string& text);
void AddTextUnlessEmpty(pugi::xml_node parent, const char* name, const std::string& text);

std::string TextOf(const pugi::xml_document& document);

// The root element of an answer. Throws AwsError when the answer isn't XML with
// that root. The node lives as long as `document`.
pugi::xml_node Load(pugi::xml_document& document, const Http::HttpResponse& response,
    const char* rootName);

bool IsTrue(const pugi::xml_node& parent, const char* name);

}  // namespace Aws::Xml
