# AIDE — AI Development Environment

**AIDE** is a cross-platform, multi-document code editor built with **Qt6** and modern **C++20**, engineered for deep, transparent integration with local and remote Large Language Models (LLMs).

It combines a fast tabbed code editor with non-blocking token streaming, atomic single-step undo (`Ctrl+Z`), chunked hierarchical project summarization (`.aide`), guided agent sessions with persistent context, a managed local LLM server runner, a connection-aware two-tier priority task queue, and an interactive Markdown & code-extraction workbench.

---

## Key Features

### 1. Editor & Streaming AI Code Transformations
* **Multi-Document Tabbed Interface**: Built on `QTabWidget` and `QPlainTextEdit` with line numbering, active line highlighting, syntax highlighting, and tab state badges for unsaved edits (`*`) and active AI tasks (`[AI]`).
* **Per-Document Non-Blocking AI Lock**: Triggering an AI operation locks only the target editor tab into read-only mode with an overlay banner and a **Cancel** button, leaving all other open documents completely responsive.
* **Incremental Streaming with Atomic Undo (`Ctrl+Z`)**: Network tokens are inserted incrementally while the model responds, without duplicating the completed response. One edit block covers the entire AI edit, so it can be reverted with a single `Ctrl+Z`. Truncated responses are rejected and streamed changes are rolled back instead of leaving partial code in the editor.
* **Encoding and External-Change Safety**: UTF-8 (with or without BOM), UTF-16 LE/BE BOM, and Latin-1 fallback are supported. Saving preserves the original BOM and dominant line endings, verifies complete atomic writes, and offers explicit UTF-8 conversion when characters cannot be represented. Binary files and invalid declared Unicode are rejected. Disk-content hashes and file watching prevent silent overwrites: clean buffers reload automatically, while modified buffers prompt before reload or overwrite.
* **Find & Replace (`Ctrl+F`)**: Search forward/backward with wrap-around, match-case and whole-word options, regular expressions with capture-group replacements, single/all replacement, match/error feedback, and persistent search/replace history.
* **Safe Failure and Cancellation**: Network errors, timeouts, and **Cancel** leave the original document unchanged. Cancellation before a response is applied does not invoke editor undo or revert unrelated user edits.
* **Multi-Turn Continuation & Follow-Ups**: Continue cut-off generations seamlessly from the exact stopping point (`Continue Last AI Generation`) or send follow-up instructions (`Continue Last AI Request (Follow-up)...`) while preserving full conversation history.
* **Two-Pane Side-by-Side Diff Viewer (`Ctrl+D`)**: Built-in LCS diff viewer with synchronized scrollbars and syntax highlighting to compare unsaved editor changes against disk or inspect AI-generated code replacements before applying them.

### 2. Connection Profiles, Local LLM Runner & Status Lamp
* **Multi-Backend LLM Support**:
  * **Ollama** (Native `/api/generate`, `/api/chat`, and `/api/tags` with NDJSON streaming).
  * **KoboldCpp** (Native `/api/extra/generate/stream` SSE, `/api/v1/generate`, and `/api/v1/model`).
  * **OpenAI-Compatible** (`/v1/chat/completions` and `/v1/models` SSE for `llama-server`, LM Studio, vLLM, and cloud providers).
* **Model Presets and Context Source Tracking**: Qwen / Qwen Coder, Gemma, Gemma 3, Nemotron, and Generic presets provide conservative starting values for temperature, top-p, output limits, and context size. `Test / Fetch Models` reads real context metadata when available (including Ollama `/api/show` and compatible `/v1/models` fields). The UI labels the context as API-detected, preset fallback, or manual override; a manual value is never overwritten by API detection.
* **Reasoning / Thinking Models Support**: Automatically detects and separates reasoning blocks (`<think>`, `<thinking>`, `<thought>`, `<|begin_of_thought|>`, and `reasoning_content` deltas) from final answers, displaying live thinking token counts and generation speed.
* **Quick Profile Switchers**: Switch between configured AI Connection Profiles directly from both the **AI Toolbar** and the **Status Bar**.
* **Local LLM Executable Process Manager**:
  * Configure a local LLM server binary (e.g., `llama-server`, `koboldcpp`) and command-line arguments per profile.
  * **Browse Model...** button with smart path substitution into CLI arguments (replaces `{model}` placeholders or updates existing `-m` / `--model` flags automatically).
  * **Start**, **Stop**, and **Restart (`Restart (Apply Changes)`)** controls with an animated indeterminate progress bar and OS-level process detection (`Toolhelp32Snapshot` on Windows, `/proc` on Linux).
  * **Auto-Start & Profile Sync**: Optional shared setting to automatically launch the configured local LLM binary on AIDE startup and automatically stop the previous process / start the new one when switching profiles.
  * **Live Process Logging**: Redirects `stdout` and `stderr` from the local LLM process directly into the **AI API Debug Console** (`[LLM_STDOUT]`, `[LLM_STDERR]`, `[LOCAL_LLM]`).
* **Status Bar Connection Indicator Lamp**:
  * **Gray Lamp (`LLM: Disconnected`)**: No verified connection. `AiTaskQueue` is paused so queued tasks never fail or spin in vain.
  * **Yellow Lamp (`LLM: Connecting...` / `LLM: Waiting for local port...`)**: Active `Test / Fetch` probe in progress, or automatic background polling (up to 2 minutes) waiting for a newly launched local LLM process to load model weights and open its HTTP port.
  * **Green Lamp (`LLM: Connected`)**: `Test / Fetch` succeeded. `AiTaskQueue` automatically unpauses and begins processing tasks.

### 3. Hierarchical Project Context & Subprojects (`.aide`)
* **Project-Wide Code / Documents Mode**: Choose **AI Mode: Code** or **Documents / Book** in the Project Explorer. The root `.aide` file stores the choice as `"project_mode": "code"` or `"documents"`; it applies to all nested subprojects and open editors. Document mode substitutes writing-oriented action labels and prompt templates, including document and collection summaries. Both prompt sets can be edited independently in **AI -> Preferences -> Prompts**. Existing projects default to Code, and switching modes preserves existing summaries without automatically regenerating them.
* **Persistent Project State**: Project and per-file prompts are saved before switching or closing projects. **Close Project** closes project documents while preserving unrelated external tabs; **Window -> Close All Documents** is available separately. Save failures keep the project open and are reported to the user.
* **Nested "Matryoshka" Subprojects**:
  * Supports both **Standalone `.aide` Subprojects** (stored in `<subfolder>/<subfolder>.aide`) and **Virtual Subprojects** (stored inside the parent `.aide` file).
  * Convert any folder between a Virtual Subproject and a Standalone `.aide` file via the Project Explorer context menu without touching source files on disk; existing file summaries migrate automatically.
* **Bottom-Up Summary Synthesis**:
  * File summaries are indexed using `SHA-256` content hashes.
  * Large files are split into line-based chunks sized from the active context budget, with a small overlap. Chunks run sequentially and each response is folded into a bounded rolling summary rather than appended to an ever-growing prompt.
  * Oversized project digests use the same sequential folding process, so hierarchical synthesis does not require all file summaries to fit in one request.
  * Subproject architectural summaries are synthesized from their direct files and child subproject summaries.
  * The root project summary is synthesized bottom-up from all nested scopes.
* **Live File System Reconciliation**: Tracks file renames and deletions via `QFileSystemWatcher`, automatically migrating summaries on rename and removing stale summaries on file deletion.
* **Recursive Summary Generator**: Interactive file-tree dialog (`AI -> Project -> Generate Summaries (Recursive)...`) with presets for missing summaries or full regeneration, respecting allowed extensions, exact filenames (`CMakeLists.txt`, `Makefile`, `Dockerfile`), and ignored directory wildcards.
* **Export Project Summaries as Wiki (Markdown)**: Exports all root, subproject, and file AI summaries into a navigable directory tree of Markdown files (`README.md` per scope with breadcrumbs and links to individual `<filename>.md` pages).

### 4. Guided Agent Sessions for Large Projects
* **Task Wizard (`AI -> Project -> Agent Session (Auto Context)...`, `Ctrl+Shift+A`)**: Guided templates cover Explore, Diagnose, Fix Bug, Small Feature, Refactor, Documentation, Draft Tests, and Document Edit. The wizard collects the goal, expected/actual behavior, acceptance criteria, hard constraints, scope, skills, step/file limits, and access mode, then shows the generated pinned task before launch.
* **Technically Enforced Access Modes**: Read-only and Plan-only modes reject `apply_patch`. Edit mode requires individual diff approval. A blank scope means the project root; a file/directory scope is enforced for every source read, search, and patch, including `..`, absolute-path, and external-file checks. Root and indexed subproject architecture summaries remain available as coarse navigation hints. Internal project symlinks are skipped to prevent recursive traversal, while links leading outside the project remain available for virtual workspaces assembled from other projects. The maximum changed-file count includes files changed before resuming a session.
* **One Action per Response**: Uses strict JSON actions through the existing AI task queue and does not depend on native tool calling. This keeps requests serial and works with small local models served by Ollama, KoboldCpp, or OpenAI-compatible servers.
* **Bounded Workspace Navigation**: Built-in `search_files`, `search_text`, `outline_file`, and `read_file` actions search first and return bounded excerpts. `read_summary` opens an in-memory project wiki (`README.md`, `<subproject>/README.md`, or `<source-path>.md`) without exporting Markdown. File summary pages are hidden unless their stored SHA-256 matches the current disk file or unsaved editor buffer. Exact source reads are limited to 500 lines / 50,000 characters per call (and an 8 MiB source-file safety limit). There are deliberately no shell, terminal, build, test, MCP, or other external-tool actions.
* **Persistent, Budget-Compacted Context**: The complete goal, constraints, access policy, and changed-file state stay pinned. Before each step AIDE tries successively smaller event budgets, aggregates old actions and failures, and reduces excerpts without altering the full journal on disk under `~/.aide/agent-sessions/<project-hash>/<session-id>.json`. If the fixed goal/instructions themselves cannot fit, the session stops with an explicit error rather than silently truncating them. Unfinished sessions can be resumed after cancellation, errors, or the step limit.
* **Verified, User-Approved Patches**: `apply_patch` requires the SHA-256 returned by a current read and a unique exact `old_text` fragment. Every proposal is shown in a diff dialog and is applied only to an unsaved editor buffer, never directly to disk. The user reviews and saves the result.
* **Small-Model Loop Guards**: Consecutive invalid responses, repeated identical actions, output truncation, context overflow, and the step limit stop or pause the session with a visible reason. The **AI Agent** dock exposes Task Wizard, Resume, Cancel, selected Skills, Activity, and State / Result.

### 5. Read-Only Git Change Review
* **Configurable Git Discovery**: Leave **AI -> Preferences -> Behavior & Summary Rules -> Git Executable** empty to auto-detect `git` from `PATH`, or select an explicit executable. The **AI -> Project -> Review Git Changes...** action is enabled only for Code projects located inside a Git repository.
* **Conservative Read-Only Commands**: Integration uses repository discovery, status, log, diff, and untracked-file enumeration only. It sets `GIT_OPTIONAL_LOCKS=0`, disables terminal prompts, pager, external diff drivers, and textconv, and never stages, commits, checks out, fetches, pulls, or otherwise modifies the repository. Git is not exposed as a general shell or agent tool.
* **Asynchronous, Bounded Discovery**: Repository detection, history, and change enumeration run through `QThreadPool` with progress feedback; stale results are ignored after a newer request or project switch. Scanning excludes `.git`, build/output, dependency, cache, and virtual-environment directories.
* **Useful Default Range**: With staged, unstaged, or untracked changes, the default review is `HEAD -> working tree`. For a clean working tree, it is `first parent -> last commit`, including root-commit and merge-aware handling. The review dialog also allows any two commits from recent history and shows a diff preview before starting.
* **Bounded, Honest Review Context**: Patch output and untracked files have explicit size limits. Untracked symlinks and common secret-file names (`.env`, private keys, credential files) are listed without reading their contents. Oversized input is further reduced at file-section boundaries to fit the model context; every truncated or context-limited review is visibly marked, and the model is instructed not to claim complete coverage or unexecuted build/test validation.
* **Streaming Review Results**: Findings arrive in the standard Markdown result window with severity ordering, file/line references, cancellation, and follow-up requests.

### 6. Hierarchical AGENTS.md Instructions & Selectable Skills
* **Automatic `AGENTS.md` Context**: AIDE reads the user-level `~/.aide/AGENTS.md`, the project-root `AGENTS.md`, and nested `AGENTS.md` files along the active file's directory path. The applicable instruction chain is included in document AI actions, project custom prompts, and file/project summary generation. Instructions from unrelated sibling directories are not included.
* **Live Instruction Preview**: The **AI Context Inspector -> Effective Context** tab displays the assembled instructions. Project `AGENTS.md` files are watched for changes, and every new AI request reads the current instruction chain.
* **Reusable Agent Skills**: User skills are loaded from `~/.aide/skills/<name>/SKILL.md`; project skills are loaded from `<project>/.agents/skills/<name>/SKILL.md`. A project skill overrides a user skill with the same name.
* **Explicit Multi-Selection with Checkboxes**: Document and project custom prompts provide a **Skills (optional)** combo box with checkboxes. Only the full instructions of explicitly selected skills are added to the request. No slash commands or other command syntax is added to prompts, and follow-up requests preserve the original system context.
* **Simple Skill Format**: Each skill requires YAML frontmatter with single-line `name` and `description` fields, followed by Markdown instructions. The `name` must match its containing directory. Invalid or incomplete skills are skipped.

### 7. Interactive Markdown, SVG & Extended Code View
* **Built-In Markdown & LaTeX Renderer**: Renders headings, tables, blockquotes, lists, fenced code blocks, and inline/display LaTeX mathematical expressions (`$...$`, `$$...$$`, `\[...\]`, Greek symbols, fractions, superscripts/subscripts, matrices, and operators).
* **Three Display Modes** (available for any `.md` editor tab via `Ctrl+Shift+M` and in the **Project Custom Prompt** result window). Markdown editor tabs open in **View Raw Markdown** mode by default:
  1. **View Raw Markdown**: Editable raw Markdown source with syntax highlighting.
  2. **View Rendered Markdown**: Clean, formatted read-only document view.
  3. **Extended Markdown Code View**: Split-pane workbench that extracts all fenced code blocks, automatically detects target file paths from headings or leading comments, matches them against existing project files (`[Existing]` vs `[New]`), and provides one-click actions:
     * **Open & Replace in Editor (Unsaved)** (reversible via `Ctrl+Z`)
     * **View Diff...** (two-pane comparison against the existing project file on disk)
     * **Open as New Tab**
     * **Save File / Fragment As...** or **Save All Detected Files...** (with unsaved-open-document protection and reported partial failures)
* **Resilient Result Window**: The two-row toolbar leaves room for document controls. Long saved-file names and status messages are elided to fit the available width, retain the full text in tooltips/accessibility text, and no longer force the window wider or prevent shrinking it.
* **SVG XML & Image Preview**: SVG editor tabs open as a read-only rendered image by default. Use the tab toolbar, tab context menu, or `Ctrl+Shift+M` to switch between the image and editable XML source with syntax highlighting. The preview reflects unsaved source edits and reports invalid SVG XML without blocking source editing.

### 8. Docks, Token Guard & Dynamic KDE Syntax Highlighting
* **AI Context Inspector Dock**: Inspect and edit the active **Document** summary and instructions, switch between the root project and any **Subproject** scope (with in-place Markdown editing and `Continue` generation), and preview the assembled **Effective Context** with character and token estimates.
* **AI Prompt History Dock**: Stores custom prompts deduplicated by `SHA-256` hash. Supports instant search, pinning to top, reordering, editing, and one-click reuse in Document or Project custom prompts.
* **AI Task Queue Dock**: Real-time monitor for the two-tier FIFO scheduler (`High Priority` user actions vs `Low Priority` background summaries). Displays batch progress, elapsed time, TTFT, generation throughput (`tok/s`), `Thinking` status, and per-task cancellation.
* **AI API Debug Console Dock**: Logs raw HTTP requests/responses, optional SSE/NDJSON stream chunks, completion statistics, and local LLM process `stdout`/`stderr`.
* **Context Window & Token Limit Check**: Automatically estimates prompt + output token requirements before execution and offers an interactive dialog to raise `Context Window` and `Max Output Tokens` (with optional saving to the active profile) if limits are exceeded.
* **Dynamic KDE Kate XML Syntax Highlighting**: Ships with built-in support for C, C++, Python, Bash, SQL, and JavaScript, plus an indexer in `Edit -> File Types & Syntax Preferences...` that fetches and installs any of the 300+ syntax XML definitions from the official KDE `syntax-highlighting` repository or imports local `.xml` files.
* **Palette-Aware Interface Themes**: Editor, docks, dialogs, Markdown views, status indicators, and code-diff controls use `QPalette` and semantic colors that follow the active dark/light theme. Open Markdown views refresh when the theme changes. Color-coded action buttons are enabled by default and can be toggled via **View -> Color Scheme -> Color-code Action Buttons**; disabling the option uses neutral buttons from the active palette.
* **Localization**: Configurable output language in `AI -> Preferences -> Behavior & Summary Rules` instructing the LLM to write Markdown explanations, summaries, and code comments in your preferred language.

---

## Architecture Overview

```text
                       ┌────────────────────────────────────────────┐
                       │                 MainWindow                 │
                       │  (Menus, AI Toolbar, Status Bar Lamp &     │
                       │   Quick Profile Switchers, Token Guard)    │
                       └──────┬───────────────┬──────────────┬──────┘
                              │               │              │
        ┌─────────────────────┴──┐     ┌──────┴───────┐   ┌──┴────────────────────────┐
        │    Project Explorer    │     │  EditorTabs  │   │ Docks:                    │
        │  (ProjectTreeModel +   │     │ (CodeEditor +│   │ - ContextInspectorDock    │
        │   Incremental Search)  │     │  3-Mode MD)  │   │ - PromptHistoryDock       │
        └───────────┬────────────┘     └──────┬───────┘   │ - AiTaskQueueDock         │
                    │                         │           │ - AiDebugConsoleDock      │
                    ▼                         ▼           └────────────┬──────────────┘
        ┌──────────────────────────────────────────────────────────────┴──────────────┐
        │                               ProjectManager                                │
        │       (Root & Nested .aide Files, Virtual Subprojects, SHA-256 Hashes,      │
        │        FileSystemWatcher Reconciliation, Markdown Wiki Exporter)            │
        └─────────────────────────────────────┬───────────────────────────────────────┘
                                              │
                         ┌────────────────────┴────────────────────┐
                         ▼                                         ▼
              ┌─────────────────────┐                   ┌─────────────────────┐
              │    SummaryWorker    │                   │     AiTaskQueue     │
              │ (Bottom-Up Scope    │──────────────────►│ (High: User FIFO    │
              │  Synthesis & Batch) │                   │  Low: Bg FIFO,      │
              └─────────────────────┘                   │  Gated by Green     │
                                                        │  Connection Lamp)   │
                                                        └──────────┬──────────┘
                                                                   │
                         ┌─────────────────────────────────────────┴──────────┐
                         ▼                                                    ▼
              ┌─────────────────────┐                              ┌─────────────────────┐
              │     AiProvider      │                              │LocalLlmProcessMgr   │
              │ (Ollama / KoboldCpp │                              │ (CLI Runner, PID    │
              │  / OpenAI Streaming │                              │  Check, Auto-Start, │
              │  & Reasoning Parser)│                              │  stdout/stderr Log) │
              └─────────────────────┘                              └─────────────────────┘
```

### Module Breakdown

| Directory | Primary Classes | Responsibilities |
| :--- | :--- | :--- |
| `src/core/` | `ConfigManager`, `ModelPresets`, `GitRepository`, `ProjectManager`, `AgentInstructions`, `SkillRegistry` | Manages global configuration, hierarchical `AGENTS.md` instructions, user/project skill discovery, connection profiles, prompt history, root and nested `.aide` files, virtual subprojects, `SHA-256` verification, and Wiki export. |
| `src/editor/` | `CodeEditor`, `EditorTabWidget` | Line number gutter, encoding/BOM/EOL preservation, external-change protection, per-tab AI lock banner, incremental atomic AI edits, Raw/Rendered/Extended Markdown tab modes, SVG XML/image preview, and OS Explorer/Terminal launchers. |
| `src/ai/` | `AiProvider`, `AiTaskQueue`, `ContextBroker`, `SummaryWorker` | Asynchronous NDJSON/SSE streaming, `<think>` tag separation, truncation detection, prompt/output context budgeting, connection-gated two-tier FIFO queue, and bottom-up file/subproject/project summary scheduling. |
| `src/agent/` | `AgentSession`, `AgentTaskTemplates`, `WorkspaceTools` | Guided task definitions, strict-JSON agent loop, persistent budget-compacted state, enforced scope/access/file limits, bounded project search/read, and SHA-256-checked diff-approved unsaved patches. |
| `src/syntax/` | `LexicalHighlighter`, `ColorScheme`, `ThemeAndSyntaxDownloader` | KDE Kate XML syntax parsing, MIME/extension mapping, Dracula/Monokai/GitHub-Light themes, and Windows dark title bar / Fusion proxy styling. |
| `src/ui/` | `MainWindow`, `AgentDock`, `AgentTaskWizard`, `GitReviewDialog`, `FindReplaceDialog`, `ContextInspectorDock`, `SkillSelectionComboBox`, `AiPreferencesDialog`, `LocalLlmProcessManager`, `ProjectPromptResultDialog`, `DiffViewerDialog`, `RecursiveSummaryDialog`, `PromptHistoryDock`, `AiTaskQueueDock`, `AiDebugConsoleDock`, `EditorPreferencesDialog`, `MarkdownRenderer`, `AppIcon` | Full GUI layout, agent session controls and trace, asynchronous Git review, find/replace, checkbox-based skill selection, local LLM process lifecycle, Markdown/LaTeX rendering, code block extraction, two-pane diffing, and preference dialogs. |
| `src/tools/` | `IconGenerator` | Build-time utility that procedurally renders `aide.ico`, `aide.svg`, and action SVG icons. |

---

## Prerequisites & Dependencies

* **C++ Compiler**: C++20 compatible (`GCC 11+`, `Clang 13+`, or `MSVC 2022`).
* **Build System**: `CMake 3.20+` and `Ninja` (recommended) or `Make`.
* **Qt Framework**: `Qt 6.2+` (`Qt6::Core`, `Qt6::Gui`, `Qt6::Widgets`, `Qt6::Network`, and `Qt6::Test` when `BUILD_TESTING=ON`).

### Installing Dependencies

#### Ubuntu / Debian
```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build pkg-config \
  libxkbcommon-dev libgl1-mesa-dev qt6-base-dev
```

#### Fedora / RHEL
```bash
sudo dnf install -y gcc-c++ cmake ninja-build qt6-qtbase-devel
```

#### macOS (Homebrew)
```bash
brew install cmake ninja qt@6
```

#### Windows
Install **Visual Studio 2022** (Desktop development with C++) and **Qt 6.x for MSVC 2022 64-bit**.

---

## Build, Run & Packaging

### Compile from Source
```bash
# Clone the repository
git clone https://github.com/your-org/aide.git
cd aide

# Configure build (Release)
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release

# Compile binary and procedural icons
cmake --build build --config Release --parallel

# Launch AIDE
./build/aide
```

### Run Automated Tests
The separate `tests/` subproject uses Qt Test and builds by default when `BUILD_TESTING=ON`. Its 20 test programs cover configuration and project storage, instructions and skills, proxy rules, model/task presets, context budgeting and compaction, chunked summaries, AI providers and streaming, task queue behavior, agent sessions, workspace search/read/patch operations, read-only Git integration, editors and tabs, encoding/external-change handling, syntax highlighting/downloads, and key UI helpers.

AI tests use an in-process fake HTTP server on loopback for Ollama, OpenAI-compatible, and KoboldCpp-style responses, including errors, delays, and streaming. They never require an external LLM. GUI tests run with Qt's `offscreen` platform plugin, and temporary directories isolate user settings and project files.

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

Git integration tests are skipped if `git` is not available in `PATH`. To build only the application, configure with `-DBUILD_TESTING=OFF`.

### Generate Installers with CPack
AIDE includes `CPack` rules for generating platform-specific installers and portable archives (`.deb` and `.tar.gz` on Linux, `NSIS .exe` and `.zip` on Windows, `.dmg` and `.tar.gz` on macOS):

```bash
cd build
cpack -C Release -B packages
```

---

## Configuration & Local LLM Setup

Open **AI -> Preferences...** to configure connection profiles and local model execution:

1. **Connection Profiles**:
   * Create presets for **Ollama (Native API)** (`http://127.0.0.1:11434`), **KoboldCpp (Native / SSE)** (`http://localhost:5001`), or **OpenAI-Compatible** (`http://localhost:5001/v1/`).
   * Switch active profiles at any time from the **AI Toolbar** or **Status Bar**.
2. **Local LLM Executable & Command Line**:
   * Enable **Use / Launch Local LLM Executable for This Profile**.
   * Click **Browse...** to select your local server binary (e.g., `llama-server.exe` or `koboldcpp.exe`).
   * Click **Browse Model...** to pick a `.gguf` / `.safetensors` / `.kobold` file from disk; AIDE automatically inserts or updates the `-m` / `--model` argument (or replaces `{model}` in your custom argument string).
   * Use **Start**, **Stop**, and **Restart (Apply Changes)** to control the process directly, or enable **Auto-start local executable on AIDE launch and switch process when changing profiles**.
3. **Read-Only Git Integration**:
   * Leave **Git Executable** empty in **Behavior & Summary Rules** for auto-detection, or browse to a specific `git` binary.
   * Open a Code project inside a repository and use **AI -> Project -> Review Git Changes...** to inspect the default range or select two commits. No repository mutation commands are provided.
4. **Connection Indicator Lamp**:
   * On startup, profile switch, or local LLM launch, AIDE automatically runs **Test / Fetch Models**.
   * While a local model is loading into memory, the status bar lamp stays **Yellow (`LLM: Waiting for local port...`)** and polls the endpoint every 2 seconds. Once the HTTP server responds, the lamp turns **Green (`LLM: Connected`)** and the AI task queue begins processing.

---

## Storage Structure

### Global User Configuration (`~/.aide/`)
Set the `AIDE_CONFIG_HOME` environment variable to use a different configuration directory. The automated test harness points it to a temporary directory on every run.

```text
~/.aide/
├── AGENTS.md            # Optional user-level instructions applied to AI requests
├── config.json          # Profiles, local executable paths/CLI args, behavior rules, prompt history, UI state
├── prompts.json         # Customizable prompt templates for all editor and project AI actions
├── skills/              # Optional user-level agent skills
│   └── <name>/
│       └── SKILL.md
├── agent-sessions/      # Full per-project agent journals; outside the source repository
│   └── <project-hash>/
│       └── <session-id>.json
├── syntax/              # Downloaded KDE Kate XML syntax definitions (cpp.xml, python.xml, rust.xml, etc.)
└── themes/              # Color scheme JSON files (dracula.json, monokai.json, github-light.json)
```

### Project Context File (`<project_name>.aide`)
Stored in the root of an opened project folder (and optionally in subfolders marked as standalone subprojects):
```json
{
  "project_name": "my_project",
  "project_mode": "code",
  "project_system_prompt": "Use C++20 and Qt6 conventions.",
  "project_summary": "Synthesized architectural overview...",
  "project_summary_llm": "ollama:qwen2.5-coder:7b",
  "project_summary_dirty": false,
  "updated_at": "2026-11-14T21:00:00Z",
  "virtual_subprojects": {
    "src/core": {
      "project_name": "core",
      "project_system_prompt": "",
      "project_summary": "Core configuration and project state management...",
      "project_summary_llm": "ollama:qwen2.5-coder:7b",
      "project_summary_dirty": false,
      "updated_at": "2026-11-14T20:58:00Z"
    }
  },
  "files": {
    "src/main.cpp": {
      "sha256": "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
      "llm_model": "ollama:qwen2.5-coder:7b",
      "user_prompt": "",
      "ai_summary": "Application entry point initializing QApplication, theme filter, and MainWindow.",
      "summary_created": true,
      "updated_at": "2026-11-14T20:55:00Z"
    }
  }
}
```

### Portable Project Instructions and Skills

```text
<project>/
├── AGENTS.md                     # Instructions for the entire project
├── src/
│   └── AGENTS.md                 # Additional instructions for files under src/
└── .agents/
    └── skills/
        └── <name>/
            └── SKILL.md          # Project skill available through the Skills combo box
```

A minimal skill file looks like this:

```markdown
---
name: architecture-review
description: Review project architecture and module boundaries.
---

# Architecture Review

1. Inspect the relevant modules and their dependencies.
2. Identify architectural regressions and undocumented assumptions.
3. Report findings with concrete file references.
```

---

## Keyboard Shortcuts

| Shortcut | Action |
| :--- | :--- |
| `Ctrl + N` | New Document |
| `Ctrl + O` | Open File... |
| `Ctrl + Shift + O` | Open Folder / Project... |
| `Ctrl + Shift + W` | Close Project (external documents remain open) |
| `Ctrl + S` | Save Current Document (schedules background summary if enabled) |
| `Ctrl + Shift + S` | Save Current Document As... |
| `Ctrl + Alt + S` | Save All Modified Documents |
| `Ctrl + D` | Compare Unsaved Changes (Two-Pane Diff Viewer) |
| `Ctrl + Shift + P` | AI Custom Prompt for Project... |
| `Ctrl + Shift + A` | Open Guided Agent Task Wizard |
| `Ctrl + Shift + M` | Toggle Markdown View Mode (Raw / Rendered / Extended Code View) |
| `Ctrl + W` | Close Active Document |
| `Ctrl + Z` / `Ctrl + Y` | Undo (reverts a completed AI edit in one step) / Redo |
| `Ctrl + F` | Find & Replace Dialog |
| `Ctrl + Tab` / `Ctrl + Shift + Tab` | Next / Previous Document Tab |
| `Ctrl + +` / `Ctrl + -` | Zoom Editor Font In / Out |
| `Ctrl + Q` | Exit Application |

---

## License

This project is licensed under the MIT License. Syntax highlighting XML definitions downloaded from the KDE `syntax-highlighting` repository into `~/.aide/syntax/` are distributed under their respective upstream licenses (MIT / LGPL).