# TEST-ONLY certificates and keys

Synthetic EC P-256 fixtures, solely for localhost test handshakes. All leaf private keys here are public test data; never use them as production credentials. The two test CA private keys were not retained. Roots and ordinary leaves are valid 2020-01-01 through 2120-01-01; expired-client expires 2021-01-01. The CRL is signed by workers-test-root and lists revoked-client. All identities use reserved `.example.test` DNS names, except the deliberate wildcard and CN-only negatives. The files are never installed by CMake.
The encrypted server key uses the public test password `test-only-password` and must be rejected without prompting.
