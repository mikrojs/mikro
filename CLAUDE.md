# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

Behavioral guidelines to reduce common LLM coding mistakes. Merge with project-specific instructions as needed.

**Tradeoff:** These guidelines bias toward caution over speed. For trivial tasks, use judgment.

## 1. Think Before Coding

**Don't assume. Don't hide confusion. Surface tradeoffs.**

Before implementing:

- State your assumptions explicitly. If uncertain, ask.
- If multiple interpretations exist, present them - don't pick silently.
- If a simpler approach exists, say so. Push back when warranted.
- If something is unclear, stop. Name what's confusing. Ask.

## 2. Simplicity First

**Minimum code that solves the problem. Nothing speculative.**

- No features beyond what was asked.
- No abstractions for single-use code.
- No "flexibility" or "configurability" that wasn't requested.
- No error handling for impossible scenarios.
- If you write 200 lines and it could be 50, rewrite it.

Ask yourself: "Would a senior engineer say this is overcomplicated?" If yes, simplify.

## 3. Surgical Changes

**Touch only what you must. Clean up only your own mess.**

When editing existing code:

- Don't "improve" adjacent code, comments, or formatting.
- Don't refactor things that aren't broken.
- Match existing style, even if you'd do it differently.
- If you notice unrelated dead code, mention it - don't delete it.

When your changes create orphans:

- Remove imports/variables/functions that YOUR changes made unused.
- Don't remove pre-existing dead code unless asked.

The test: Every changed line should trace directly to the user's request.

## 4. Goal-Driven Execution

**Define success criteria. Loop until verified.**

Transform tasks into verifiable goals:

- "Add validation" → "Write tests for invalid inputs, then make them pass"
- "Fix the bug" → "Write a test that reproduces it, then make it pass"
- "Refactor X" → "Ensure tests pass before and after"

For multi-step tasks, state a brief plan:

```
1. [Step] → verify: [check]
2. [Step] → verify: [check]
3. [Step] → verify: [check]
```

Strong success criteria let you loop independently. Weak criteria ("make it work") require constant clarification.

---

**These guidelines are working if:** fewer unnecessary changes in diffs, fewer rewrites due to overcomplication, and clarifying questions come before implementation rather than after mistakes.

## Project Overview

mikrojs is an experimental JavaScript runtime for microcontrollers, powered by QuickJS-NG. It targets ESP32 via ESP-IDF and provides JS APIs for filesystem (LittleFS), GPIO, WiFi, HTTP, and timers. The core runtime is a standalone C++ library (`packages/@mikrojs/native/`) with zero ESP-IDF dependencies, enabling host-side testing. The codebase has two sides: C/C++ firmware (C++23, C11) and a Node.js/TypeScript tooling workspace at the root. Inspired by [txiki.js](https://github.com/saghul/txiki.js).

## Repository Layout

The project is a pnpm workspace (pnpm 10.30.1, Node >= 24). Key areas:

- **`packages/@mikrojs/quickjs/`** — QuickJS-NG engine wrapper package
  - `deps/quickjs/` — QuickJS-NG source (git submodule)
  - `quickjs.cmake` — Shared CMake module (dual-mode: CMake target + variable exports for ESP-IDF)
  - `qjsc.js` — Builds the `qjsc` bytecode compiler into `bin/` when CMake configures (`quickjs.cmake` runs it), rebuilding it when the engine sources change
  - `apply-patches.js` — Repo only (not published): syncs the submodule and applies `patches/*.patch`; the root `postinstall` and `quickjs.cmake` run it
  - `index.js` — Exports `cmakePath`, `includePath`, `qjscPath`
- **`packages/@mikrojs/native/`** — Standalone C++ library + Node-API addon
  - `include/mikrojs/` — Public headers (`mikrojs.h`, `platform.h`, `private.h`, etc.)
  - `src/` — Portable source files (runtime, modules, timers, REPL, etc.)
  - `runtime/` — TypeScript runtime modules (bundled to bytecode during CMake build)
  - `addon/` — Node-API addon (binding.cpp, runtime_wrap, platform_node)
  - `scripts/` — Build scripts for bytecode generation (esbuild bundling + qjsc compilation)
  - `test/` — Host-side tests (run via CMake/ctest)
  - `cmake.js` — Exports `cmakePath`, `includePath`, `srcPath`, `scriptsPath`, `runtimePath`, `bytecodeCmakePath`
- **`packages/@mikrojs/firmware/`** — ESP-IDF firmware package (`@mikrojs/firmware`)
  - `components/mikrojs/` — ESP-IDF adapter (compiles standalone lib + ESP-specific modules)
- **`esp32/`** — Thin consumer of `@mikrojs/firmware`; contains `CMakeLists.txt`, `package.json`, `.gitignore`, `main/main.cpp`, and `test/`
- **`packages/mikrojs/`** — CLI tool (`mikro`/`mikrojs` commands) built with Ink/React for terminal UI
- **`packages/@mikrojs/`** — Shared packages: `analyze-imports`, `eslint-plugin`, `esptool`. Board and driver packages can be added here as workspace members.
- **`scripts/`** — Workspace package (`@repo/scripts`) for repo tooling (agent detection, etc.)
- **`packages/create-mikrojs/`** — Project scaffolding tool (`npm create mikrojs`)
- **`examples/`** — Example projects (`blank`, `blinky`, `neopixel`, `pwm-led`, `schema`, `sntp`, `uart`, `wifi-fetch`, `wifi-access-point`, and more)

Git submodules: `packages/@mikrojs/quickjs/deps/quickjs` (QuickJS-NG) and `packages/@mikrojs/native/deps/nanocbor`, which the root `postinstall` checks out, so `pnpm install` fetches everything the host build, the ESP32 firmware and `pnpm check` need. The RP2 port's submodules (`ports/rp2/deps/`) are `update = none` in `.gitmodules`, so recursive clones skip them; `pn setup:rp2` fetches them and reports missing tools (Pico SDK, Arm toolchain).

ESP-IDF (>= 6.1) is a prerequisite for ESP32 firmware builds. Install via [EIM](https://docs.espressif.com/projects/idf-im-ui/en/latest/): `eim install -i v6.1 -t all -n true`. `pn mikro idf <args>` runs `idf.py` through `eim run` when ESP-IDF is not active in the shell (no manual activation needed).

## Build & Development Commands

### Standalone library (host)

```sh
pnpm run build:lib               # CMake build of libmikrojs.a (includes bytecode generation)
pnpm run test:lib                # Run host-side C++ tests (ctest)
pnpm run coverage:lib            # Instrumented build + tests + gcovr report; enforces the
                                 # line/branch ratchet floors in packages/@mikrojs/native/gcovr.cfg
pnpm run coverage:lib:open       # Same, then opens the HTML details report in the browser
pnpm run clean:lib               # Remove CMake build directory
```

Or directly:

```sh
cd packages/@mikrojs/native
cmake -B build && cmake --build build
ctest --test-dir build --output-on-failure
```

### Node.js / TypeScript side

```sh
pnpm install                    # Install all workspace dependencies (root postinstall syncs nanocbor and QuickJS, and patches QuickJS)
pnpm dev                        # Watch mode: recompile TS, rebuild native addon, serve docs
pnpm build                      # Build everything (C++ + TypeScript + docs)
pnpm build:cpp                  # Build C++ only (libmikrojs.a + native addon)
pnpm build:ts                   # Build TypeScript packages only
pnpm build:docs                 # Build documentation site
pnpm typecheck                  # Type-check all packages (tsc --noEmit)
pnpm lint                       # Run eslint (with @mikrojs/eslint-plugin)
pnpm fmt                        # Format with oxfmt
pnpm fmt:check                  # Check formatting
pnpm precommit                  # Runs lint + fmt:check
pnpm check                      # Full check: build:cpp + build:ts + typecheck + lint + fmt:check + knip + tests
pnpm knip                       # Check for unused code/exports
pnpm vitest                     # Run JS/TS tests
pnpm fw esp32c6-generic        # Build the full generic image for one chip and flash it (fw build --flash)
```

### ESP-IDF / C++ side

Requires ESP-IDF >= 6.1 via [EIM](https://docs.espressif.com/projects/idf-im-ui/en/latest/). One-time setup:

```sh
eim install -i v6.1 -t all -n true
```

`mikro idf` (the CLI command) runs `idf.py` with its arguments, through `eim run` when ESP-IDF is not active, and builds into `.mikro/build-fw` (`.mikro/build-fw-<folder>` for a project in a folder of the package) unless `-B` is given. From `esp32/`:

```sh
pn mikro idf set-target esp32c6  # or esp32, esp32s3, etc.
pn mikro idf build flash monitor
pn test                           # on-device test suite (builds in esp32/test/build)
```

If tests error, try `cd test && pn mikro idf -B build fullclean` first.

**Important:** `sdkconfig.defaults` is only applied when `sdkconfig` does not exist. To apply changes from `sdkconfig.defaults`, delete `sdkconfig` and re-run `pn mikro idf set-target <target>` (the target must be re-set since it's stored in `sdkconfig`).

Tests use doctest (Catch2-style `TEST_CASE` macros) and run on-device via serial monitor. Test files live in `packages/@mikrojs/firmware/components/mikrojs/test/` with tags: `[runtime]`, `[modules]`, `[timers]`, `[fs]`, `[gpio]`, `[pwm]`, `[wifi]`, `[http]`, `[stdio]`, `[repl]`, `[abort]`. You can build tests for a specific component with `pn mikro idf -B build -T xxxxx build` in `esp32/test`.

## Architecture

### Standalone Library (`packages/@mikrojs/native/`)

The core runtime is a platform-independent C++ library. It abstracts platform-specific operations via `MIKPlatform` (defined in `include/mikrojs/platform.h`):

```c
typedef struct MIKPlatform {
    int64_t (*get_boot_us)(void);       /* High-res timer, resets on deep sleep */
    int64_t (*get_rtc_us)(void);        /* RTC timer, survives deep sleep */
    uint32_t (*random)(void);
    void (*restart)(void);
    void (*yield)(void);
    size_t (*get_free_system_mem)(void);
    size_t (*get_min_free_system_mem)(void); /* All-time low watermark */
    size_t (*get_total_system_mem)(void);
    bool (*get_fs_info)(const char* label, size_t* total, size_t* used);
    void (*log)(int level, const char* tag, const char* fmt, ...);
    int (*stdout_write)(const void* buf, size_t len);
    int (*stderr_write)(const void* buf, size_t len);
    int (*stdin_read)(void* buf, size_t len);
    const char* (*get_device_id)(void);     /* Unique device ID, or NULL */
    const char* (*get_wakeup_cause)(void);  /* Sleep wake cause; hook may be NULL */
    const char* (*get_chip_name)(void);     /* Chip id ("esp32c6"); NULL on hosts */
    void (*get_chip_info)(MIKChipInfo* info); /* sys.board facts; NULL on hosts */
} MIKPlatform;
```

A default POSIX implementation (`src/platform_posix.cpp`) is provided for desktop builds. The ESP32 adapter provides an ESP-IDF implementation (`packages/@mikrojs/firmware/components/mikrojs/platform_esp32.cpp`).

### QuickJS Package (`packages/@mikrojs/quickjs/`)

Wraps the QuickJS-NG engine source as a workspace package. Provides:

- `quickjs.cmake` — Shared CMake module with include guard. For normal CMake consumers, creates a `quickjs` static library target. For ESP-IDF, exports `QUICKJS_SOURCES`, `QUICKJS_INCLUDE_DIR`, `QUICKJS_COMPILE_OPTIONS` variables.
- `qjsc` — Bytecode compiler, built on demand by `qjsc.js` when `quickjs.cmake` is configured (standalone, addon and firmware builds alike), and cached in `bin/` with a stamp of the engine sources. The package has no install script. Path exported as `QJSC_EXECUTABLE` in CMake and `qjscPath` in JS.

### ESP-IDF Component (`packages/@mikrojs/firmware/components/mikrojs/`)

The firmware package's Node code (the `mikro-fw` CLI and the native module resolver) is TypeScript in `src/`. `bin/mikro-fw.js` runs `src/cli.ts` directly when `src/` exists, as it does in this repo (Node strips the types), so firmware builds need no `build:ts`; a published package has only `dist/`. Relative imports in `src/` name the `.ts` files, and `tsc` rewrites them to `.js` (`rewriteRelativeImportExtensions`).

A thin adapter that:

- Reads the `@mikrojs/quickjs` and `@mikrojs/native` paths from variables that `project.cmake` sets: its one Node call (`resolve.cmake` runs `bin/mikro-fw.js inputs`, the package's `mikro-fw` bin) resolves them together with the native modules
- Compiles QuickJS and mikrojs sources directly (ESP-IDF requires `idf_component_register(SRCS ...)`)
- Runs its own bytecode generation (esbuild bundle + qjsc compile) during the build
- Provides `platform_esp32.cpp` (ESP-IDF platform implementation)
- Contains ESP-specific modules: GPIO (`mik_gpio.cpp`), WiFi (`mik_wifi.cpp`), HTTP (`mik_http.cpp`), serial I/O (`mik_serial_io.cpp`)
- Provides the device store (`mik_device_store.cpp`): LittleFS and NVS behind `MIKDeviceStore` (`packages/@mikrojs/native/include/mikrojs/device_store.h`). The deploy and config handlers and the OTA install core are portable (`packages/@mikrojs/native/src/`) and reach storage through it. The test supervisor (`mik_test_supervisor.cpp`) is portable too and takes a runtime factory
- ESP-specific public API in `include/mikrojs_esp32.h`
- Backward-compatible wrapper headers in `include/` (forward to `mikrojs/` headers)
- `MIK_Main()` entry point: the default firmware bootstrap (NVS, LittleFS, JS runtime, REPL, deploy/config protocols)

### Custom Firmware Projects

External consumers can build custom firmware without cloning the monorepo by depending on published npm packages. A custom firmware project needs:

```
my-firmware/
├── package.json        # depends on @mikrojs/firmware + optional board/driver pkgs
├── CMakeLists.txt      # find_package(MikroFirmware REQUIRED COMPONENTS esp32 NO_DEFAULT_PATH)
└── main/
    ├── CMakeLists.txt
    └── main.cpp        # calls MIK_Main() or custom logic
```

The `@mikrojs/firmware` package is a CMake package, `MikroFirmwareConfig.cmake`; its `esp32` component includes `project.cmake`. `project.cmake` validates the ESP-IDF version, compiles in the native modules the project lists, and applies sdkconfig/partition defaults. `mikro idf` resolves `@mikrojs/firmware` from the project under the `cmake` export condition and passes `-DMikroFirmware_DIR`; plain `idf.py` cannot build a firmware project. Native modules are not discovered from installed dependencies: the project's `CMakeLists.txt` lists them before `find_package` (overridable with `-D` or the environment; `-D` > env > `set()`):

```cmake
set(MIKROJS_NATIVE_MODULES "@mikrojs-examples/chip-temperature")   # native modules to compile in, by import specifier
```

`src/inputs.ts` resolves each entry through `src/manifest.ts` to the package export whose `native` condition targets C/C++ source, and adds that file's directory as an ESP-IDF component.

A **native module** is a module written in C/C++ and compiled into the firmware. `examples/drivers/chip-temperature` is a complete one.

- **Declaration**: a package export whose `native` condition targets the source, for example `".": {"types": "./chiptemp/chiptemp.d.ts", "native": "./chiptemp/chiptemp.cpp"}`. An optional `default` is a JS version for host tools.
- **Registration**: the C registers under that import specifier with `MIK_REGISTER_PUBLIC_MODULE`. The component's `CMakeLists.txt` must define `MIK_PACKAGE_NAME`, and the specifier's package prefix is checked at compile time.
- **Validation**: apps import it directly (no `native:` name; app code cannot import `native:*`), so it must validate its arguments. The package may also export JS that imports it; that JS deploys with the app.
- **Build and deploy**: it is compiled in only when the project lists it. The CLI leaves the import external, deploys nothing of it, and gates the deploy on the device reporting the module.
- **Component names**: ESP-IDF names a component after its directory, so the directory names must be unique within one firmware.
- **App modules**: an app can map a `#` import in its own `imports` field to C/C++ in the same form (exact or `*` pattern keys). The firmware project lists it as `#name`; `src/inputs.ts` resolves it in the nearest package at or above the project with a matching `imports` entry. Its component defines no `MIK_PACKAGE_NAME`, which makes the compile-time check accept only `#` names. The CLI refuses a `#` native import from any package other than the app (the cwd's package), since `#` names are per package but the firmware's registry is global.
- **App as firmware project** (`examples/chip-temperature`): the firmware's `CMakeLists.txt` sits next to the app's `package.json`, which depends on `@mikrojs/firmware`. A firmware folder inside an app also works, with no `package.json` of its own. The firmware's name (`MIK_BOARD_NAME`: `sys.board.name`, and the `fw` identity that guards custom firmware from the CLI's auto-reflash) is `MIKROJS_BOARD_NAME`, else the name in the nearest `package.json` at or above the project: the app's. The component writes it, the description, the chip and the version to `firmware.json` in the build folder.

A **board package** is prebuilt firmware plus an optional JS library (pins, pre-wired peripherals, a tsconfig preset). See `docs/develop/creating-boards.md`.

- **Config**: `boards.config.ts` at the package root (`defineBoards` from `mikro`; types and `checkBoardsConfig` in `@mikrojs/firmware/boards`) lists the boards by export key (`.` or `./<board>`): `chip`, `name` (default: the export's specifier), `description`, `sdkconfig`, `partitions`, `nativeModules`, and `project` (a firmware project of the package's own, the exception). Only the board's author reads it; apps read `exports` and `firmware.json`.
- **Declaration**: an export with a `firmware` condition pointing at the image's `firmware.json`, e.g. `".": {"firmware": "./dist-fw/full/firmware.json"}`, which must match the config (`<dist>/full/` for `.`, `<dist>/<board>/full/` for `./<board>`; `dist` defaults to `dist-fw`). The image folder holds what `mikro fw build` copies from a build: `firmware.json`, `flasher_args.json` and the files it flashes. It is gitignored and published through `files`.
- **Building**: `mikro fw build` (in the package; `--board` for one) generates a firmware project per board in `.mikro/fw-<board>` (a `CMakeLists.txt` that sets the board's name, description and native modules, its settings concatenated into `sdkconfig.defaults`, its partition table), builds it into `.mikro/build-fw-<board>` with `-DIDF_TARGET`, writes the image and checks the package. A board with its own `project` gets its name and description as `-D` instead. There is no building firmware on top of a board from an app.
- **Images**: `images: [{ble: false}, …]` on a board builds leaner images (`no-ble`, `no-ble+no-wifi`), or with `{matter: true}` a Matter image (BLE commissioning; settings and partition table from `@mikrojs/firmware`'s `sdkconfig.matter` and `partitions_matter.csv`), into `dist-fw/<board>/<image>/` beside `full/`, one image per folder; the CLI finds them by their folders (`imageFolders` in `boards.ts`), and before the full image is built a board loads from them (`fullBuilt: false`) while `fw check` reports the full image missing. `mikro flash --features wifi` picks the leanest image with those features, `--features no-<feature>` the full image without that feature, and `--features min` the leanest of all; without it a reflash keeps the leanest image with the device's features (`chooseImage`). Details in docs/develop/creating-boards.md.
- **Name**: the board names itself; the name in `firmware.json` is what the firmware reports. `@mikrojs/firmware/src/boards.ts` reads and checks board packages (`loadBoards`, `checkBoardPackage`, schema from `@mikrojs/schema`); `mikro flash` finds boards among the project's dependencies, and `mikro fw check` / `fw build` check them.
- **Boards on the generic firmware**: a config entry `{firmware: '<chip>-generic', name?, description?}` builds nothing. `fw build` writes its `firmware.json` (`{name, description, firmware}`, no image) into `<dist>/<board>/full/`; `loadBoards` returns such boards in `generic`, and the CLI maps them onto the bundled image (`BoardInfo.firmware`). `mikro flash` writes the board's name into a copy of the generic app binary (`cli/lib/boardName.ts`: ESP-IDF's `.rodata_custom_desc` at image offset 0x120, magic `MIKB` + 64 bytes, checksum and SHA-256 recomputed), so the device reports it as `sys.board.name`/`board` while `sys.firmware.name`/`fw` stay `<chip>-generic`.
- **Generic images**: `mikro` itself is a board package for the generic boards (`<chip>-generic`, explicit short names in `packages/mikro/boards.config.ts`), images in `packages/mikro/dist-fw/<chip>-generic/full/`, exported as `mikro/<chip>-generic`, each with `no-ble` and `no-ble+no-wifi` images (esp32 also `no-wifi`, c5/c6/s3 also `matter`) (`dist-fw/<chip>-generic/no-ble/`), checked by `mikro fw check` before publishing. Apps get them with `mikro`: the CLI takes the images of the app's own `mikro`, else its own (`cli/lib/bundledImages.ts`), and discovery skips that package, so the generic boards stay the fallback. CI builds one image per job (the matrix is `mikro fw list --json` in `packages/mikro`, so boards.config.ts is the only list) with `mikro fw build --board <board> --image <image>`; the release job moves the image folders side by side and `fw check` compares them with the config. Keep vendor boards out: every install downloads these images. `esp32/` stays the dev and test project; its builds report `@mikrojs/firmware-dev`, so the CLI treats them as custom firmware.

A **driver** is code for a peripheral, in one of two flavors:

- **Native**: a native module (`examples/drivers/chip-temperature`).
- **Pure JS**: regular JS using `mikro/spi`, `mikro/i2c`, etc. (`examples/drivers/bme280`). Bundles with the user's app.

Native modules need not be drivers (a codec, a numeric routine); the contract is the same.

The `esp32/` directory in this repo is itself a thin consumer of `@mikrojs/firmware`, dogfooding the same workflow.

Platform-specific modules self-register via `MIK_REGISTER_MODULE()` at file scope and are lazily initialized on first import. No manual init calls in `main.cpp` are needed:

```c
// In mik_sleep.cpp:
MIK_REGISTER_MODULE(sleep, "native:mikro/sleep", mik__sleep_init, nullptr, nullptr)

// In mik_http.cpp (with loop consumer):
MIK_REGISTER_MODULE(http, "native:http", mik__http_init, mik__http_consume, mik__http_destroy)
```

### Runtime Lifecycle

`MIKRuntime` (defined in `private.h`) wraps a QuickJS `JSRuntime`/`JSContext` and owns a timer registry (`MIKTimerRegistry*`), registered loop consumers, and built-in JS objects. Created via `MIK_NewRuntime()` or `MIK_NewRuntimeOptions()` (with `mem_limit` and `stack_size`), driven by `MIK_Loop()`, freed via `MIK_FreeRuntime()`.

Environment variables are set via `MIK_SetEnvVar()` before calling `MIK_RebuildEnv()`. On ESP32, `MIK_LoadEnvFromNVS()` reads NVS and calls `MIK_SetEnvVar()` for each entry.

### Module System

Custom module loader (`modules.cpp`) supports:

- **ES6 modules** — standard JS modules loaded from filesystem
- **JSON imports** — `.json` files auto-wrapped in ``export default JSON.parse(`...`)``
- **Pre-compiled bytecode** — `.bjs` files compiled on host via `qjsc -b`
- **Built-in modules** — `mikrojs/` prefix, loaded from bytecode table in `builtins.cpp`

Module normalization resolves relative paths (`.` and `..`). Non-relative names pass through unchanged.

`import.meta` properties: `url`, `main`, `dirname`, `basename`, `path`, `env`.

### Adding Built-in Modules

Built-ins are registered in `builtins.cpp` via a `mik_builtin_t` table (name + pre-compiled bytecode data). The loader matches `mikrojs/` prefixed names and deserializes bytecode via `JS_ReadObject`.

### Adding Properties to Native Modules

When adding a new property to a `native:*` module (e.g. `native:sys`), two places must be updated:

1. The `_api_init` function (e.g. `mik__sys_api_init` in `mik_sys.cpp`) which sets the property on the namespace object via `JS_SetPropertyStr`
2. The corresponding exports array in `mikrojs.cpp` (e.g. `sys_exports[]`) which registers it as a module export via `JS_AddModuleExport`

Missing step 2 means the property exists on the internal namespace but `import {prop} from 'native:xxx'` resolves to `undefined`.

### Bytecode Generation Pipeline

Runtime module bytecode headers are generated during each CMake build (both standalone lib and ESP-IDF):

1. **Bundle**: `scripts/bundle-runtime.js` uses esbuild to bundle each TypeScript runtime module (`packages/@mikrojs/native/runtime/*.ts`) into a single JS file, marking `native:*` and `mikrojs/*` imports as external.
2. **Compile**: `scripts/compile-bytecode.sh` runs `qjsc` (built by `@mikrojs/quickjs`'s `qjsc.js`) on each bundled JS file to produce a C header with a bytecode array.
3. **Include**: `builtins.cpp` includes the generated headers from `${CMAKE_CURRENT_BINARY_DIR}/gen/`.

The `qjsc` executable is built from the same QuickJS source as the runtime, guaranteeing bytecode version compatibility.

### Dependency Graph

```
mikrojs (CLI) → @mikrojs/native → @mikrojs/quickjs
@mikrojs/firmware → @mikrojs/native + @mikrojs/quickjs
```

### Error Handling

- `mik_throw_errno(ctx, err)` — throws a JS error from an errno value
- `mik_new_error(ctx, err)` — creates (but does not throw) a JS error from errno

### Logging and Propagating Errors (JS/TS)

The console prints an error value in full (name, message, extra fields, stack, cause chain), so always hand it the error object. This applies to runtime code, examples, docs, and skills alike; consumers copy what they see.

- Log: `console.error('WiFi connect failed:', result.error)`. Never `console.error('failed: %s', err.name)`, `.message`, `String(err)`, or a template string; each drops the rest of the error.
- Return: propagate the typed error as-is (`if (!r.ok) return r`), or add context with `err(new Error('download failed', {cause: r.error}))`. Never flatten to `{message: r.error.name}`.
- Panic: `result.orPanic('wifi required')` keeps the error as the cause. Never ``panic(`failed: ${result.error.name}`)``.
- Caught exception to Result: carry the thrown value as `cause`, not `e.message`.

### Feature Philosophy

Every feature starts at [minus 100 points](https://learn.microsoft.com/en-us/archive/blogs/ericgu/minus-100-points). Don't add APIs, globals, or abstractions speculatively. A feature must justify itself with a concrete use case before it gets added, regardless of how small or easy it would be to implement. On a microcontroller this is doubly important: every global costs RAM per runtime instance, every module increases binary size, and every API is a maintenance commitment on a platform where debugging is hard.

When considering WinterTC or other standard APIs, only implement what has a demonstrated need. "It's in the spec" or "it's trivial" are not sufficient justification.

### Naming Conventions (C/C++)

- Public C API: `MIK_PascalCase` (e.g. `MIK_NewRuntime`)
- Internal functions: `mik__snake_case` with double underscore (e.g. `mik__timers_init`)
- Internal macros: `MIK__CAPS` with double underscore
- Public macros: `MIK_CAPS`
- Internal structs/enums: `MIKPascalCase` (e.g. `MIKWifiStatus`, `MIKPwmState`)
- Native JS class names: `PascalCase` (e.g. `Spi`, `I2c`, `Wifi`, `Pwm`)

### Naming Conventions (TypeScript / Public API)

- **Acronyms as words**: Treat acronyms as regular words with only the first letter capitalized. This avoids `XMLHttpRequest`-style inconsistencies. Examples: `Spi`, `SpiOptions`, `I2c`, `Pwm`, `Wifi`, `WifiStatus`, `Sntp`, `SntpOptions`. Not `SPI`, `I2C`, `PWM`, `WiFi`.
- **Classes/interfaces**: `PascalCase` (e.g. `Spi`, `NeoPixel`, `WifiConnectionInfo`)
- **Error types**: `PascalCaseError` (e.g. `SpiError`, `WifiError`, `PwmError`)
- **Singleton instances**: `camelCase` (e.g. `wifi`, `sntp`)
- **GPIO vocabulary**: `gpio` is the number (parameter and property name, e.g. `DigitalOut(gpio)`, `handle.gpio`); in prose, "GPIO pin" means the physical pin; board labels (`D7`) or roles (`led`) are aliases that live in board packages and app code, never in `mikro/*` signatures.

### Export Conventions

All public modules use **named exports only** (no default exports). This keeps import syntax consistent across the entire API surface:

```ts
import {wifi} from 'mikro/wifi'
import {Spi} from 'mikro/spi'
import {DigitalOut} from 'mikro/gpio'
import {sntp} from 'mikro/sntp'
```

### Handle Factories

The public API exposes no constructors and no `new`. Handles come from PascalCase factory functions that share the handle type's name and return a `Result` (`DigitalOut(15)` returns `Result<DigitalOut, GpioError>`, the way `fs.open` returns `Result<FileHandle, FSError>`). Declare the pair with declaration merging: `interface DigitalOut` plus `declare function DigitalOut(...)`. Implementations still use classes (native QuickJS classes or TS classes), because prototype methods are shared across instances.

### GPIO Claims

Every module or driver that configures a GPIO pin claims it with `MIK_ClaimGpio(gpio, "ClassName")` (or `MIK_ClaimGpios` for several, which on a conflict releases the ones it claimed and returns a `GpioInUse` Result) and releases it with `MIK_ReleaseGpio(gpio, "ClassName")` in `end()` and the finalizer. A handle lives until `end()`, even when the app no longer refers to it. Call `MIK_KeepHandle(ctx, obj)` when creating the handle and `MIK_DropHandle(ctx, this_val)` in `end()`. The finalizer then runs only after `end()` or at runtime teardown. The console's GPIO pins are claimed at boot with owner `console`.

## Release Notes

The PR title (conventional commits) decides the version bump and the changelog entry. A PR can add longer release notes, such as migration steps, as a markdown file in `.changeset/` named after the change plus a 4-character random suffix (`cli-require-esm-7f3a.md`, not generated word lists; see `.changeset/README.md`); the release PR puts the text under the PR's changelog entry and deletes the file.

## Pre-commit Hooks

Lefthook runs different pre-commit checks depending on whether the committer is a human or an AI agent (detected via `std-env`, see `scripts/is-agent.js`).

- **Human developers**: fast staged-file `lint` + `fmt:check`
- **AI agents**: staged-file `lint` + `fmt:check`, plus full `build:cpp`, `build:ts`, `knip`, `test:js`, `test:lib`

## Code Style

### C/C++

Google base style, 4-space indent, 100-char line limit, left-aligned pointers (`int* ptr`), sorted includes, attached braces (K&R), no short if-statements on single line, indent case labels, namespace indentation.

### TypeScript

Linting via ESLint (with `@mikrojs/eslint-plugin`), formatting via `oxfmt`. Run `pnpm lint` and `pnpm fmt:check` to verify.
