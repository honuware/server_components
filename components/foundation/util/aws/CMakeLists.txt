# AWS request signing (Signature Version 4) and the AWS credential chain, for any
# component that calls an AWS service over HTTPS. No AWS SDK: two small files on
# util/http and libsodium's SHA-256 and HMAC-SHA256.
target_sources(honuware_foundation
    PRIVATE
    aws_credentials.h
    aws_credentials.cpp
    aws_signature.h
    aws_signature.cpp
)

target_sources(${HONUWARE_TESTS_TARGET}
    PUBLIC
    aws_credentials_test.cpp
    aws_signature_test.cpp
)

target_link_libraries(honuware_foundation PUBLIC ${LIBSODIUM_LIB})
