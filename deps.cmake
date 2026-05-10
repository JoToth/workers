# Optional source dependencies for Workers tooling.
# This file is intentionally not used by the core Workers library target.

cppdeps_add(
  NAME argtree
  PROVIDES argtree::argtree
  GIT_REPOSITORY https://github.com/JoToth/argtree.git
  TAG v0.1
  BUILD HEADER_ONLY
)
