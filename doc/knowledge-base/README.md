# Open Salamander knowledge base

Notes for developers who are getting to know this codebase. They were written by reading the
source in December 2026, at commit `a201fa3`. Where a note and the code disagree, trust the code.
File references are relative to the repository root.

| # | Document | Read it when you want to… |
|---|---|---|
| 01 | [Overview](01-overview.md) | get the big picture, the repo layout, and the glossary (SPL, SLG, panels, enablers…) |
| 02 | [Core architecture](02-core-architecture.md) | understand `salamand.exe`: startup, main window, panels, threads, configuration, and where each feature lives |
| 03 | [Plugin system & SDK](03-plugin-system.md) | understand how plugins load, the `spl_*.h` interfaces, viewer plugins, and how to write one |
| 04 | [Plugin catalog](04-plugin-catalog.md) | see which plugins exist, what they do, and which ones build |
| 05 | [Build & tooling](05-build-and-tooling.md) | build, run, sign, translate, and format the code |
| 06 | [Common libraries](06-common-libraries.md) | use the in-house containers, strings, tracing, and the WinLib window framework |
| 10 | [DBViewer plugin deep dive](10-dbviewer-plugin.md) | work on the table viewer (`.dbf`, `.csv`, SQLite, JSON, Excel, Parquet), add a format, or check its limits |
| 11 | [DBViewer as a standalone app](11-dbviewer-standalone.md) | compare the options for running DBViewer without Salamander, with a work breakdown |
| 20 | [Performance review](20-performance-review.md) | pick performance work: known slow spots, quick wins, incidental bugs, and what is already well optimized |
