# ABI reference input

`reference-source.zip` is the exact source-only comparison input for the four-mode historical ABI and public-header regression. It contains no work logs, interpreter sources or build products. SHA256: `e5ae9edeabc0a862b6746dff92fc91fdb67ae63d5bf78ad43b7d756356f1e0f5`. It is not the shipped library and is never installed.

U12: the archive is retained unchanged as historical evidence. Its CMake
version is 1.0.0, but it is a pre-release reference, not the original 0.4.0
or the official 1.0.0 ABI. The old byte-retention validator is historical.
`epoch1-candidate-headers.sha256` is the reviewed U11/U12 candidate public
header snapshot (all 44 files). The gate checks it without regenerating it. The documentation audit reviewed
comment-only changes to `multinode/factory.hpp` and
`runtime/multinode_message_admission.hpp` and updated only their hashes;
no declarations or executable code changed.
Intentional subsequent header changes require explicit review and a reference
update. The final ABI reference is frozen only after full 1.0.0 qualification.
