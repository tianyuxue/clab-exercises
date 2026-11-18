> **历史记录（2026-11-18）**：本计划已执行；当前题库已进一步移除英文内容。

# 中文优先内容试点实现计划（历史记录）

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement task-by-task.

**目标：**以 `01-vlan-trunk` 为试点，让中文成为主内容，英文压缩为摘要，并将 lint 放宽为技术一致性检查。

**架构：** `clablings` lint stops enforcing heading/inline-code parity and git-based staleness. It keeps code-block and link parity. `01-vlan-trunk` gets a native Chinese rewrite, concise English summaries, and polished Chinese YAML fields. The same pattern then rolls out to remaining chapters.

**技术栈：** Go 1.25, goldmark, YAML content, `clablings lint`.

**Spec:** `clab-exercises/docs/superpowers/specs/2026-10-31-chinese-first-content-design.md`

## Global Constraints

- Preserve all commands, code blocks, links, node names, VLAN/AS IDs, and experiment facts.
- Chinese prose must not mirror English sentence order; English is a summary, not a translation.
- 不得修改拓扑、脚本、断言或实验行为。
- Do not rewrite `docs/superpowers/` historical docs.
- Run `clablings lint` after content changes.

---

### Task 1: Technical parity lint

**Files:**
- Modify: `clablings/internal/i18n/markdown.go`
- Modify: `clablings/internal/i18n/markdown_test.go`
- Modify: `clablings/internal/content/lint.go`
- Modify: `clablings/internal/content/parity_test.go`
- Modify: `clablings/internal/cli/lint.go`
- Modify: `clablings/internal/cli/lint_test.go`
- Delete: `clablings/internal/i18n/stale.go`
- Delete: `clablings/internal/i18n/stale_test.go`

- [x] Replace `MarkdownParity` with `TechnicalParity`: compare normalized fenced code blocks (multiset) and link destinations (multiset); ignore headings and inline code.
- [x] Remove `TranslationParity` staleness warnings and the `i18n.LastCommit` dependency.
- [x] Update tests: different structure passes; code body/language and links still fail; localized comments allowed.
- [x] Run `go test ./...` and `go vet ./...` in `clablings`.

### Task 2: Content style guide

**Files:**
- Modify: `clablings/docs/superpowers/specs/2026-09-19-clablings-content-style-guide.md`
- Modify: `clablings/docs/superpowers/specs/2026-09-20-clablings-i18n-parity-design.md` (superseded note only)

- [x] Document Chinese-first authoring, English summary rules, and technical-parity lint.
- [x] Add the calque/long-sentence checklist from the pilot.

### Task 3: `01-vlan-trunk` concept

**Files:**
- Modify: `clab-exercises/chapters/01-vlan-trunk/concept.zh.md`
- Modify: `clab-exercises/chapters/01-vlan-trunk/concept.en.md`

- [x] Rewrite the Chinese concept as a native engineering article using the approved sample.
- [x] Replace the English concept with a concise summary that keeps both command blocks.

### Task 4: `01-vlan-trunk` exercise docs

**Files:**
- Modify: `clab-exercises/chapters/01-vlan-trunk/exercises/*/README.zh.md` (4)
- Modify: `clab-exercises/chapters/01-vlan-trunk/exercises/*/README.en.md` (4)

- [x] Rewrite Chinese READMEs for natural technical Chinese; keep commands exact.
- [x] Reduce English READMEs to task/fix/verify summaries.

### Task 5: `01-vlan-trunk` YAML Chinese

**Files:**
- Modify: `clab-exercises/chapters/01-vlan-trunk/chapter.yaml`
- Modify: `clab-exercises/chapters/01-vlan-trunk/exercises/*/exercise.yaml` (5)

- [x] Polish Chinese title/objectives/brief/hints/assertion names/hints and quiz text.
- [x] Keep English fields accurate and concise; do not alter commands, IDs, or assertions.

### Task 6: Verification

- [x] Run `cd clablings && go run ./cmd/clablings lint --root ../clab-exercises`.
- [x] Run `go test ./...` in `clablings`.
- [x] Render `clablings read 01-vlan-trunk --lang zh` and inspect the result.
- [x] Check English summary length and command/link completeness.
- [x] Report the pilot and ask for approval before rolling out to the other 8 chapters.
