# Contributing

Thanks for contributing to Workers. This document describes how to contribute to the project and the expectations for contributors.

## Development rules

- Keep generated files out of the source tree.
- Route build, documentation, coverage, benchmark, and test outputs into `${CMAKE_BINARY_DIR}`.
- When adding a new target that generates files, also make sure it participates in cleanup.
- Follow the existing code style and conventions in the project. Keep formatting consistent with surrounding code.
- Avoid magic numbers for semantic values such as process exit statuses, protocol states and policy limits. Use descriptive enums, named constants or existing standard/kernel symbols. Keep externally observable numeric contracts stable during refactoring; tests should retain independent expectations. Ordinary arithmetic and API-required literals need not be named mechanically.
- Contributors should run tests before submitting changes. New features should include tests where applicable.

## Recommended workflow

```bash
cmake --preset dev
cmake --build --preset dev -j
```

Run tests when applicable:

```bash
cmake --preset tests
cmake --build --preset tests -j
ctest --preset tests
```

## Branching strategy

Use feature branches to implement new capabilities. Branches that are no longer maintained for over 180 days may be deleted.

## Commits

### Cleaning before commit

Before committing, remove the standard preset build trees directly from the repository root:

```bash
cmake -P tools/prune.cmake
```

If you also used manual build directories such as `build/manual`, run `clean-all` in each of those build directories as well.

### Think before commit

- Instead of large commits, use small commits that implement the feature step by step.
- Each commit must leave the branch in a working state. Commits must not introduce broken or incomplete changes.
- It is the committer’s responsibility to choose appropriate commit messages.
- Commit messages must be clear and descriptive.
- The title should summarize the change and include the feature or component affected. The body should explain what was changed and why.

    Example:
    ```
    build: add clean-all target for generated files

    Ensures all generated artifacts are removed from the source tree.
    ```

- Please be respectful in all interactions. Abusive, offensive, or inappropriate language will not be tolerated and may result in removal of contributions or access restrictions.

## Submitting changes
- Fork the repository and create a feature branch
- Submit a pull request with a clear description of the changes. Pull requests should be focused, well-described, and limited in scope.
- Link related issues when applicable

## Notes for new build tooling

When adding coverage, documentation, release, or benchmarking logic:

- Prefer `${CMAKE_BINARY_DIR}` for outputs
- Register build-tree artifacts with native `clean` where possible
- Keep `clean-all` able to remove anything that could still leak into the source tree
- Update `.gitignore` and the documentation when new generated artifacts appear
