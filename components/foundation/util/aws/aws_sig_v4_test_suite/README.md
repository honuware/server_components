# AWS Signature Version 4 test suite

Copied unchanged from `tests/aws-signing-test-suite/v4` of
https://github.com/awslabs/aws-c-auth at commit
`24bae874ee6964b56f1ccc9aac6cae220f699907` (Apache License 2.0; see `LICENSE`
and `NOTICE` here). `aws_signature_test.cpp` reads every folder. Never edit a
value: a failing case means the signer is wrong.

Per case: `context.json`, `request.txt` and the three `header-*` files. Left out:

- the `query-*` files: the signer signs with headers, not in the query string;
- the `*-unnormalized` cases: only Amazon S3 signs a path without normalizing it;
- `post-sts-header-after`: it adds the session token after signing; the signer
  always signs it.
