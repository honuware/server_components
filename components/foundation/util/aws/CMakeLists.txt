# AWS request signing (Signature Version 4) and the AWS credential chain, for any
# component that calls an AWS service over HTTPS. No AWS SDK: two small files on
# util/http and libsodium's SHA-256 and HMAC-SHA256.
#
# aws_api is what a service's client sends its requests with. cloudfront_client and
# route53_client are the two services a new site needs, and aws_stand_in is both of
# them (and public DNS) made up, for tests and walkthroughs.
if(NOT PUGIXML_LIB)
    message(FATAL_ERROR "honuware needs pugixml: add it to this app's conanfile.py "
        "and conan.lock, as honuware's own have it.")
endif()
target_sources(honuware_foundation
    PRIVATE
    aws_api.h
    aws_api.cpp
    aws_credentials.h
    aws_credentials.cpp
    aws_signature.h
    aws_signature.cpp
    aws_stand_in.h
    aws_stand_in.cpp
    aws_xml.h
    aws_xml.cpp
    cloudfront_client.h
    cloudfront_client.cpp
    route53_client.h
    route53_client.cpp
)

target_sources(${HONUWARE_TESTS_TARGET}
    PUBLIC
    aws_client_test_util.h
    aws_api_test.cpp
    aws_credentials_test.cpp
    aws_signature_test.cpp
    aws_stand_in_test.cpp
    cloudfront_client_test.cpp
    route53_client_test.cpp
)

target_link_libraries(honuware_foundation PUBLIC ${LIBSODIUM_LIB})
# Only the clients' .cpp files include it.
target_link_libraries(honuware_foundation PRIVATE ${PUGIXML_LIB})
