# argtree vendor slot

Place `argtree` here if you want to build `workers_cli` without network fetches:

```
third_party/argtree/include/argtree/argtree.hpp
```

The core `Workers` library does not depend on `argtree`. Only the optional `workers_cli` target uses it.

Upstream: https://github.com/JoToth/argtree
License: BSD-3-Clause
