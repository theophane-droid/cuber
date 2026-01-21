---
title: "Documentation"
---


This folder contains the VM documentation in Markdown.

## Read locally

Any Markdown viewer works. Start here:

- `architecture.md`
- `bytecode.md`
- `assembler_guide.md`
- `host_api.md`
- `memory_layer.md`

## Build a documentation website with Hugo

This repository includes a minimal Hugo site in `site/`.

### Prerequisites

- Hugo (recommended: Hugo Extended)

### Build steps

From the repository root:

```sh
make docs
```

This will:

1. Sync `docs/*.md` into `site/content/docs/`
2. Run `hugo` to generate a static site into `site/public/`

### Serve locally

```sh
make docs-serve
```

Then open the printed URL in your browser.

### Manual commands

```sh
./tools/sync_docs.sh
hugo -s site -d public
```

The generated site will be in `site/public/`.
