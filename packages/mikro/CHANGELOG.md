# Changelog

## 0.26.0 (2026-12-29)

### Breaking changes

- **cli:** keep device env vars on deploy unless given --env-file ([#649](https://github.com/mikrojs/mikro/pull/649))

  Deploys no longer change the environment variables on a device. `mikro dev`, `mikro deploy` and `mikro test` only report how they differ from `.env`. To write a file to the device, specify the name of the .env file:

  ```sh
  pn mikro deploy --env-file .env
  ```

  This also **deletes** the variables that are not in the file.

  Update scripts and CI jobs that relied on `.env` being copied. If you also have a `.env.production`, name both, or the variables that are only in `.env.production` are deleted:

  ```sh
  pn mikro deploy --env-file .env --env-file .env.production
  ```

  The same goes for scripts that already use `--env-file`: it now replaces `.env` and `.env.<mode>` instead of adding to them. `--no-auto-env` is removed.
- **quickjs:** upgrade quickjs-ng to v0.19.0 ([#641](https://github.com/mikrojs/mikro/pull/641))

  Mikro.js now runs on QuickJS-NG v0.19.0, which uses a new bytecode version. An app already on a device will not load on the new firmware. Flash the firmware, then deploy the app again:

  ```sh
  mikro flash
  mikro deploy
  ```

  `performance.timeOrigin` is now the wall-clock time when the runtime started, instead of time since boot. If the clock is not set at startup, `performance.timeOrigin` is near 1970 and does not change after the clock syncs.

### Bug fixes

- **native:** keep modules loaded while a live module imports them ([#642](https://github.com/mikrojs/mikro/pull/642))

  `withUnload()` now keeps a module loaded while another loaded module still has a static import of it, as the docs describe. It also keeps the imports of a module that is still evaluating. Before, both were unloaded, and a later failed import could crash the runtime.

### Other

- fix markdown formatting in changeset ([#645](https://github.com/mikrojs/mikro/pull/645))
- **rp2:** use the quickjs freertos option instead of a patch ([#644](https://github.com/mikrojs/mikro/pull/644))
- **release:** keep the shared pnpm cache out of published builds ([#643](https://github.com/mikrojs/mikro/pull/643))
- **deps:** update dependency tar to v8.2.0 ([#632](https://github.com/mikrojs/mikro/pull/632))
- **repo:** fetch port dependencies only when needed ([#638](https://github.com/mikrojs/mikro/pull/638))
- **deps:** update dependency @shikijs/vitepress-twoslash to v4.7.0 ([#633](https://github.com/mikrojs/mikro/pull/633))
- **deps:** update dependency @swc/core to v1.16.32 ([#630](https://github.com/mikrojs/mikro/pull/630))

## 0.25.2 (2026-12-20)

### Bug fixes

- **cli:** prevent serial reads stalling on Node 26.4 and later ([#624](https://github.com/mikrojs/mikro/pull/624))
- **deploy:** show the unpacked size and hide the device staging path ([#623](https://github.com/mikrojs/mikro/pull/623))

### Other

- **cache:** stop firmware jobs restoring another image's ccache ([#627](https://github.com/mikrojs/mikro/pull/627))
- **releaser:** move the next tag along with latest on release ([#625](https://github.com/mikrojs/mikro/pull/625))
- **deps:** update dependency knip to v6.57.0 ([#621](https://github.com/mikrojs/mikro/pull/621))

## 0.25.1 (2026-12-20)

### Features

- **flash:** offer the Pico boards for a board in BOOTSEL mode ([#618](https://github.com/mikrojs/mikro/pull/618))

### Bug fixes

- **deps:** update dependency pretty-ms to v10 ([#604](https://github.com/mikrojs/mikro/pull/604))

### Other

- **boards:** document the Raspberry Pi Pico 2 and Pico 2 W ([#620](https://github.com/mikrojs/mikro/pull/620))
- **releaser:** skip tagging when the tag already exists on HEAD ([#619](https://github.com/mikrojs/mikro/pull/619))
- **deps:** update actions/download-artifact digest to 9000827 ([#530](https://github.com/mikrojs/mikro/pull/530))
- **deps:** update dependency tar to v8.1.10 ([#612](https://github.com/mikrojs/mikro/pull/612))

## 0.25.0 (2026-12-20)

### Features

- **rp2:** make the Pico 2 and Pico 2 W installable with mikro flash ([55802239](https://github.com/mikrojs/mikro/commit/558022393c844aae17fa4345e554eaa9124e510f))

  Mikro.js now runs on the Raspberry Pi Pico 2 and Pico 2 W (RP2350), as an experimental target. `mikro` ships an image for each board: `pico2` for the Pico 2 and other RP2350 boards without a radio, and `pico2w` for the Pico 2 W. To install it on a new board, hold the BOOTSEL button while you plug it in, then run:

  ```sh
  mikro flash --board pico2w
  ```

  After that, `mikro flash` with no `--board` flashes the same board the device runs, and `mikro dev`, `mikro deploy`, `mikro test` and the other device commands work as on an ESP32. When picotool is installed, `mikro flash` uses it to reboot a running board; without picotool it reboots the board over USB and copies the image to its `RP2350` drive. `mikro erase` on a Pico needs picotool.

  Both boards have GPIO, I2C, SPI, PWM, UART, NeoPixel, I2S, the filesystem, kv and sleep. The Pico 2 W adds WiFi, UDP, SNTP, HTTP, BLE and over-the-air app updates. The Pico 2 has no network stack, so a deploy of an app that imports `mikro/udp`, `mikro/sntp`, `mikro/http/request` or `mikro/http/server` to it is refused. Board packages of your own are still ESP32 only.
- **rp2:** add WiFi, networking, OTA and BLE on the Pico 2 W ([535adc82](https://github.com/mikrojs/mikro/commit/535adc82ec7813525d0000b844b45390864c366f))
- **rp2:** run Mikro.js on the RP2350 ([622891c7](https://github.com/mikrojs/mikro/commit/622891c74de912b2b764a802193c3315a85d2783))
- **repl:** let an in-place restart end tests and wait for the host ([#614](https://github.com/mikrojs/mikro/pull/614))
- **firmware:** report ip and neopixel as features ([#611](https://github.com/mikrojs/mikro/pull/611))

  Firmware features are now `ip`, `ble`, `i2s`, `matter`, `neopixel` and `wifi`, the names `features` in `mikro.config.ts` and `mikro flash --features` take. The CLI assumes `ip` and `neopixel` for firmware flashed before this release, which doesn't report them.

  `mikro/http/server` needs the `ip` feature rather than `wifi`, and its types resolve under the `mikro:ip` condition. The presets grant it. If your `tsconfig.json` sets its own `customConditions`, add `mikro:ip`.

  `mikro test` skips a test file that imports a module the firmware lacks and reports it as skipped. Features listed under `features` in `mikro.config.ts` still stop the run.
- **module:** add available() and remove sys.board.features ([#610](https://github.com/mikrojs/mikro/pull/610))

  `sys.board.features` and the `BoardFeature` type are gone. An app that reads `board.features` no longer type-checks, and on the device the property is `undefined`. To check whether the firmware has an optional module, use `available()` from `mikro/module`:

  ```ts
  import {available} from 'mikro/module'

  if (available('mikro/ble')) {
    const {ble} = await import('mikro/ble')
  }
  ```
- **matter:** make pairing simpler with codes and QR from the CLI ([#607](https://github.com/mikrojs/mikro/pull/607))

### Bug fixes

- **create-mikro:** stop pnpm swapping preview builds for older ones ([#616](https://github.com/mikrojs/mikro/pull/616))
- **ble:** stop the port when service registration fails ([#608](https://github.com/mikrojs/mikro/pull/608))

### Other

- **quickjs:** build QuickJS on the Pico SDK ([c32e359d](https://github.com/mikrojs/mikro/commit/c32e359de77c93ad989150225638b24cf57b3aac))
- **cache:** warm firmware ccache nightly on main ([#615](https://github.com/mikrojs/mikro/pull/615))
- **deps:** update dependency vue to v3.5.48 ([#605](https://github.com/mikrojs/mikro/pull/605))

## 0.24.1 (2026-12-18)

### Features

- **ota:** report each watch() round to an onResult callback ([#580](https://github.com/mikrojs/mikro/pull/580))
- **native:** recover cleanly from native out-of-memory ([#573](https://github.com/mikrojs/mikro/pull/573))

### Bug fixes

- **matter:** stay up when BLE fails to start for lack of RAM ([#590](https://github.com/mikrojs/mikro/pull/590))
- **native:** improve accuracy of types and error messages ([#587](https://github.com/mikrojs/mikro/pull/587))
- **cli:** handle partly built local firmware images ([#586](https://github.com/mikrojs/mikro/pull/586))
- **cli:** send HELLO when the console attaches after a deploy ([#585](https://github.com/mikrojs/mikro/pull/585))
- **ota:** explain operator warnings and let new projects lint OtaConfig ([#583](https://github.com/mikrojs/mikro/pull/583))
- **firmware:** let TLS use PSRAM and report both when a connect fails ([#579](https://github.com/mikrojs/mikro/pull/579))
- **firmware:** print native warnings and errors on the device console ([#575](https://github.com/mikrojs/mikro/pull/575))
- **quickjs:** build qjsc on demand instead of via postinstall ([#567](https://github.com/mikrojs/mikro/pull/567))

### Other

- **deps:** update dependency @types/node to v24.19.5 ([#576](https://github.com/mikrojs/mikro/pull/576))
- update dependencies and move to eslint-plugin-import-x ([#602](https://github.com/mikrojs/mikro/pull/602))
- run TypeScript with plain node, keep tsx only for the CLI ([#600](https://github.com/mikrojs/mikro/pull/600))
- **deps:** update dependency wrangler to v4.176.0 ([#598](https://github.com/mikrojs/mikro/pull/598))
- **renovate:** batch dev dependency updates into one PR ([#601](https://github.com/mikrojs/mikro/pull/601))
- **deps:** update dependency oxfmt to ^0.83.0 ([#597](https://github.com/mikrojs/mikro/pull/597))
- **deps:** update dependency tsx to v4.23.16 ([#592](https://github.com/mikrojs/mikro/pull/592))
- **deps:** update dependency knip to v6.56.2 ([#596](https://github.com/mikrojs/mikro/pull/596))
- **deps:** update dependency eslint-plugin-package-json to v1.15.1 ([#588](https://github.com/mikrojs/mikro/pull/588))
- **releaser:** show progress and pending packages while promoting ([#595](https://github.com/mikrojs/mikro/pull/595))
- **deps:** update dependency vite to v8.4.4 ([#593](https://github.com/mikrojs/mikro/pull/593))
- **deps:** update dependency eslint to v10.17.0 ([#594](https://github.com/mikrojs/mikro/pull/594))
- **deps:** update dependency prettier to v3.10.3 ([#591](https://github.com/mikrojs/mikro/pull/591))
- **deps:** update dependency lefthook to v2.3.3 ([#589](https://github.com/mikrojs/mikro/pull/589))
- **deps:** update dependency acorn to v8.19.2 ([#581](https://github.com/mikrojs/mikro/pull/581))
- **deps:** update dependency conventional-commits-parser to v7.1.5 ([#582](https://github.com/mikrojs/mikro/pull/582))
- **env:** document MIK_LOG_LEVEL ([#584](https://github.com/mikrojs/mikro/pull/584))
- **deps:** clear audit advisories with cmake-js 9 and lockfile refresh ([#578](https://github.com/mikrojs/mikro/pull/578))
- **deps:** update dependency @types/react to v19.3.4 ([#577](https://github.com/mikrojs/mikro/pull/577))
- **deps:** update cloudflare/wrangler-action digest to 953926a ([#459](https://github.com/mikrojs/mikro/pull/459))
- **deps:** update actions/upload-artifact digest to cf430e0 ([#532](https://github.com/mikrojs/mikro/pull/532))
- **deps:** update amannn/action-semantic-pull-request action to v6.1.4 ([#537](https://github.com/mikrojs/mikro/pull/537))
- say a TLS handshake out of memory fails its request, not the chip ([#574](https://github.com/mikrojs/mikro/pull/574))
- **deps:** update dependency @swc/core to v1.16.31 ([#572](https://github.com/mikrojs/mikro/pull/572))
- **deps:** update dependency @shikijs/vitepress-twoslash to v4.6.1 ([#571](https://github.com/mikrojs/mikro/pull/571))
- **deps:** update dependency ubuntu to v26 ([#541](https://github.com/mikrojs/mikro/pull/541))
- **e2e:** clear RTC storage before the kv tests ([#570](https://github.com/mikrojs/mikro/pull/570))
- **deps:** update peter-evans/create-pull-request digest to 197560e ([#533](https://github.com/mikrojs/mikro/pull/533))
- **deps:** update pnpm/setup digest to 731dfb6 ([#536](https://github.com/mikrojs/mikro/pull/536))
- **deps:** update actions/create-github-app-token digest to f418cff ([#529](https://github.com/mikrojs/mikro/pull/529))
- **deps:** update dependency tar to v8.1.9 ([#538](https://github.com/mikrojs/mikro/pull/538))
- **releaser:** move dist-tags first when every package is available ([#569](https://github.com/mikrojs/mikro/pull/569))

## 0.24.0 (2026-12-13)

### Breaking changes

- **cli:** trace static file usage instead of deploying static folder ([#550](https://github.com/mikrojs/mikro/pull/550))

  The build no longer deploys a whole `static/` folder. It deploys each file the app reads with `readFile` or `readStream` from `mikro/fs`, when the path is a relative string, or `import.meta.dirname` followed by a string. A file read by a path made at runtime, such as `` `${import.meta.dirname}/static/${name}` ``, is no longer on the device. List those files in `build.include`:

  ```ts
  export default defineConfig({
    build: {include: ['app/static/**']},
  })
  ```

  The recommended ESLint config warns about these reads with `@mikrojs/no-untraced-file-read`. The build now also fails when a file that the app reads by a known path is missing.

  In a bundled app (`build.bundle`), `import.meta.dirname` in a module is now that module's own folder, as it is without bundling. It used to be the entry's folder in every module.
- **sys:** read the app's name and version from mikro/sys ([#548](https://github.com/mikrojs/mikro/pull/548))

  **Breaking:** an app can no longer import its own `package.json`: `mikro build` fails, and the recommended ESLint config reports `@mikrojs/no-package-json-import`. Read the name and version from `mikro/sys` instead:

  ```ts
  // Before
  import pkg from '../package.json' with {type: 'json'}
  console.log(pkg.version)

  // After
  import {app} from 'mikro/sys'
  console.log(app.version)
  ```

  `app.name` and `app.version` are `undefined` when `package.json` does not have them. No other field of `package.json` is available on the device. A dependency's `package.json` can still be imported. Custom firmware needs a rebuild against this release before apps can use `app`.
- **firmware:** keep the deployed build in a read-only /build folder ([#543](https://github.com/mikrojs/mikro/pull/543))

### Features

- **cli:** add user global shell helper delegating to project local cli ([#553](https://github.com/mikrojs/mikro/pull/553))

  `mikro` now works on its own inside a project, without `npx` or `pn` before it. Install the shell helper once, from any project:

  ```sh
  npx mikro shell install
  ```

  The command also prints one line for the shell's startup file, which turns on completion. A completion file installed by hand with `mikro completion <shell>` can be deleted.

  A globally installed `mikro` now runs the project's own `mikro` inside a project, so an old global install no longer fails in projects that need a newer version.
- **matter:** let apps run as Matter accessories ([#551](https://github.com/mikrojs/mikro/pull/551))

  New `mikro/matter` module, in a new Matter image for the ESP32-C5, ESP32-C6 and ESP32-S3 (`pn mikro flash --features matter`). See the [docs](https://mikrojs.dev/api/matter) and the [matter-light example](https://github.com/mikrojs/mikro/tree/main/examples/matter-light).
- **eslint-plugin:** add prefer-ts-extension rule ([#535](https://github.com/mikrojs/mikro/pull/535))

### Bug fixes

- **flash:** erase the app filesystem when partition layout changes ([#566](https://github.com/mikrojs/mikro/pull/566))
- **cli:** make mikro through the shell helper find package bins ([#565](https://github.com/mikrojs/mikro/pull/565))
- **udp:** reject ports past 65535 instead of wrapping them ([61e9ddf6](https://github.com/mikrojs/mikro/commit/61e9ddf6b301c3c28e9199cd446e1f8f414ba565))

  In `mikro/udp`, a port past 65535 makes `bind()` throw a RangeError and `send()` a TypeError. Port 70000 used to become port 4464.
- **wifi:** get credential lengths right and range-check TX power ([1abef5dc](https://github.com/mikrojs/mikro/commit/1abef5dcfb255739babb519010172f1aa8b7ca57))

  WiFi networks with a 32-byte SSID or a 64-digit hex password connect; the last character was cut off. A longer SSID or password, which could never match, now fails with `ConfigFailed` from `wifi.connect()` and `ApStartFailed` from `wifi.ap.start()`. `wifi.connect({txPower})` fails with `SetFailed` outside 2 to 21 dBm.
- **http:** stop a restarted server panicking on a request still in flight ([aa0f6565](https://github.com/mikrojs/mikro/commit/aa0f6565ce4098ff53af8e13e4ffa3df2dc057f5))
- **http:** warn when a streamed body reads a request header ([8d90ce4c](https://github.com/mikrojs/mikro/commit/8d90ce4c5783f47f2d1739c10d7cd63405b4b8e8))

  The HTTP server warns when a streamed response body reads `req.headers`. The lookup still gets `undefined`, because ESP-IDF drops the request headers once it sends the response headers. Read the headers you need in the handler, before you return the body.
- **firmware:** fix sleep range checks, scan status, http chunks, uart reads and BLE listeners ([64c86f36](https://github.com/mikrojs/mikro/commit/64c86f368f3853f2e1bb5b15f2a60964e2bf6154))

  `deepSleep()` throws a RangeError for a timer that is NaN or infinite, and for a wake-up GPIO that the chip does not have.
- **native:** check allocations in observables and the test runner ([15c86c11](https://github.com/mikrojs/mikro/commit/15c86c11c987134d50f0d722285db65b3a9ba25e))
- **wifi:** stop a connect retry from reconnecting after disconnect() ([4807f809](https://github.com/mikrojs/mikro/commit/4807f8097a29c0bbaeab3f807cd5a18211052a6a))

  `wifi.disconnect()` cancels a `connect()` that waits to retry. The pending `connect()` resolves with the error of its last attempt, instead of trying again after the delay.
- **native:** follow WHATWG for lone surrogates, the BOM and invalid UTF-8 ([572cffc9](https://github.com/mikrojs/mikro/commit/572cffc992d7bc905b722836b21dd4187d1d1e7a))

  `TextDecoder` follows the WHATWG Encoding standard. It replaces each invalid UTF-8 sequence with one U+FFFD, where it used to write one for each byte, and drops a byte-order mark at the start of the text. `TextEncoder` and CBOR encode a lone surrogate as U+FFFD. The `text()` and `json()` methods of an HTTP response do the same, so `json()` now accepts a body that starts with a byte-order mark. `new TextEncoder().encode()` with no argument returns an empty `Uint8Array`.
- **native:** import .json and .txt files as values, not template literals ([f22b450f](https://github.com/mikrojs/mikro/commit/f22b450fb3a72fb233534ecd3afcec4306311ecb))

  `.json` and `.txt` imports keep their content as written. Backslashes, backticks and `${` in these files were read as escapes or template expressions.
- **native:** stop the Node addon crashing on disposal, RPC and preprocessor errors ([60a9adf3](https://github.com/mikrojs/mikro/commit/60a9adf3be553bbd37b8cf8fee8aabf707a36c5f))
- **native:** keep the simulator running after a REPL error ([0d7eb29a](https://github.com/mikrojs/mikro/commit/0d7eb29a5acb0c788646921276ea2d42d149af0a))
- **native:** stop leaving exceptions pending after a normal return ([28c4e043](https://github.com/mikrojs/mikro/commit/28c4e043644b1e3942fc65b5347b01e392d0d486))

  `request()` rejects with a TypeError when `body` is not a string or a `Uint8Array`. An `ArrayBuffer` body used to be dropped without an error. `undefined` and `null` still mean no body.
- **native:** stop app-reachable overflows in decode, paths, inspect, uart and http ([846db352](https://github.com/mikrojs/mikro/commit/846db35282b8c8ff0da4e9fac2129c13a8671d39))

  The console and `inspect` show at most 10 levels of nesting, also when you ask for `Infinity`, and at most 100 items of an array, typed array, `Map` or `Set`, followed by a count of the rest, such as `... 200 more items`.
- **ota:** refuse re-entrant watch() and fix own-transport config and finish() ([9856bd26](https://github.com/mikrojs/mikro/commit/9856bd26760a7299d1259bdad712ab5f7164efd6))
- **native:** fix crashes and leaks that app code can trigger ([c5b0a6ea](https://github.com/mikrojs/mikro/commit/c5b0a6ea068b7fc535807a237940513bd45ddc93))
- **http:** make cancel() wake blocked requests and plug a headers promise leak ([#560](https://github.com/mikrojs/mikro/pull/560))
- **cli:** label boot figures as free RAM and show MB with two decimals ([#557](https://github.com/mikrojs/mikro/pull/557))
- **native:** reject module paths too long for import.meta ([#556](https://github.com/mikrojs/mikro/pull/556))
- **config:** export full WifiCountryCode union from mikro ([#554](https://github.com/mikrojs/mikro/pull/554))
- **cli:** fix issue with picking a leaner image when full image is missing ([#549](https://github.com/mikrojs/mikro/pull/549))
- **gpio:** refuse flash and PSRAM pins instead of crashing ([#546](https://github.com/mikrojs/mikro/pull/546))
- **cli:** keep console.log in production builds by default ([#542](https://github.com/mikrojs/mikro/pull/542))
- **tsconfig:** allow .ts extensions in app imports ([#523](https://github.com/mikrojs/mikro/pull/523))
- **cli:** require apps to be esm ([#522](https://github.com/mikrojs/mikro/pull/522))
- **firmware:** stop timers firing up to a tick late ([#521](https://github.com/mikrojs/mikro/pull/521))
- **test:** build the watchdog test on dual-core chips ([#520](https://github.com/mikrojs/mikro/pull/520))
- **firmware:** avoid freezing on log lines when no attached USB reader ([#517](https://github.com/mikrojs/mikro/pull/517))

### Performance

- **native:** serve mikro/ota and mikro/env from C ([#562](https://github.com/mikrojs/mikro/pull/562))
- **native:** shrink builtin bytecode and replace TS wrappers with C ([#561](https://github.com/mikrojs/mikro/pull/561))
- **firmware:** build mbedTLS as a TLS client only ([#531](https://github.com/mikrojs/mikro/pull/531))
- **firmware:** run event loop without waiting for next tick ([#519](https://github.com/mikrojs/mikro/pull/519))
- **console:** drop per-line fsync and char-by-char line building ([#518](https://github.com/mikrojs/mikro/pull/518))

### Other

- **ota:** fix clang-tidy error in OTA module test ([#564](https://github.com/mikrojs/mikro/pull/564))
- **native:** cover pending exceptions in response close, the REPL and the addon ([429cd06d](https://github.com/mikrojs/mikro/commit/429cd06d66fbe3501f7c056377d43b775cd76503))
- **native:** improve memory safety ([#559](https://github.com/mikrojs/mikro/pull/559))
- **firmware:** compile only Matter clusters used by mikro/matter ([#558](https://github.com/mikrojs/mikro/pull/558))
- fix stale API and CLI references and simplify prose ([#555](https://github.com/mikrojs/mikro/pull/555))
- **firmware:** give the C5 a test ADC pin ([#547](https://github.com/mikrojs/mikro/pull/547))
- **firmware:** pick chip and image when running the firmware workflow ([#545](https://github.com/mikrojs/mikro/pull/545))
- **releaser:** add release notes from changeset(ish) files ([#544](https://github.com/mikrojs/mikro/pull/544))
- **deps:** update dependency @swc/core to v1.16.30 ([#540](https://github.com/mikrojs/mikro/pull/540))
- **deps:** update dependency lefthook to v2.3.1 ([#539](https://github.com/mikrojs/mikro/pull/539))
- use .ts for relative imports ([#534](https://github.com/mikrojs/mikro/pull/534))
- **deps:** update dependencies ([#528](https://github.com/mikrojs/mikro/pull/528))
- **deps:** update dependency terser to v5.51.3 [security] ([#526](https://github.com/mikrojs/mikro/pull/526))
- run pr title check on pull_request instead of pull_request_target ([#524](https://github.com/mikrojs/mikro/pull/524))
- **prebuilds:** move darwin build off retired macos-14 runner ([#515](https://github.com/mikrojs/mikro/pull/515))

## 0.23.0 (2026-11-21)

### Breaking changes

- **http:** remove onPanic from createServer ([#509](https://github.com/mikrojs/mikro/pull/509))
- **quickjs:** upgrade quickjs-ng to v0.18.0 ([#506](https://github.com/mikrojs/mikro/pull/506))

### Features

- **cli:** make logs tail wait for a device that is not connected ([#513](https://github.com/mikrojs/mikro/pull/513))
- **result:** add safe() and tryCall() for code that throws ([#511](https://github.com/mikrojs/mikro/pull/511))
- **cli:** share exit keys across interactive screens, rework REPL keys ([#502](https://github.com/mikrojs/mikro/pull/502))

### Bug fixes

- **console:** hide the reported-error marker from user code ([638ffda](https://github.com/mikrojs/mikro/commit/638ffdad617a6e91be98aabed59e86635a348765))
- **http:** panic when nextRequest throws instead of stopping quietly ([#510](https://github.com/mikrojs/mikro/pull/510))
- **cli:** support --force in `mikro fw build --flash` ([#508](https://github.com/mikrojs/mikro/pull/508))
- **wifi:** return InitFailed instead of failing the import ([#507](https://github.com/mikrojs/mikro/pull/507))
- **repl:** report each run's boot memory after an in-place restart ([#503](https://github.com/mikrojs/mikro/pull/503))
- **create-mikro:** re-ask on existing folder, stop pnpm install failing in a new app ([#501](https://github.com/mikrojs/mikro/pull/501))
- **firmware:** silence s_console warning on plain ESP32 ([#497](https://github.com/mikrojs/mikro/pull/497))

### Other

- **oom:** allocate one large buffer instead of filling the heap ([a9506dc](https://github.com/mikrojs/mikro/commit/a9506dc8c790aabc49ed0c2bf0489ec29e873a98))
- **native:** read ESP32 board facts through the get_chip_info hook ([#505](https://github.com/mikrojs/mikro/pull/505))
- **native:** share the NimBLE host code between chips ([#504](https://github.com/mikrojs/mikro/pull/504))
- **native:** let ports outside ESP-IDF report board info ([#500](https://github.com/mikrojs/mikro/pull/500))
- **native:** portable library for deploy, config, test supervisor + OTA ([#499](https://github.com/mikrojs/mikro/pull/499))

## 0.22.0 (2026-09-30)

### Features

- **releaser:** add min_bump to bump 0.x minor ([#496](https://github.com/mikrojs/mikro/pull/496))
- **boards:** let boards use generic firmware with custom name ([#493](https://github.com/mikrojs/mikro/pull/493))
- **test:** add mikro test --isolate and free device RAM during test runs ([#489](https://github.com/mikrojs/mikro/pull/489))
- **create-mikro:** scaffold board packages with --board ([#488](https://github.com/mikrojs/mikro/pull/488))
- **boards:** give ESP32 BLE apps 17 KB more RAM with a no-wifi image ([#483](https://github.com/mikrojs/mikro/pull/483))
- **cli:** add support for `--features no-\<feature\>` ([#477](https://github.com/mikrojs/mikro/pull/477))
- **firmware:** make the boot recovery window configurable ([#478](https://github.com/mikrojs/mikro/pull/478))
- **firmware:** add an opt-in automatic light sleep ([#476](https://github.com/mikrojs/mikro/pull/476))
- **create-mikro:** ask for the chip only for a firmware project ([#470](https://github.com/mikrojs/mikro/pull/470))
- **cli:** rename mikro flash --target to --chip ([#466](https://github.com/mikrojs/mikro/pull/466))
- **boards:** rename fw prepack to fw build and add --parallel, --flash and fw list ([#463](https://github.com/mikrojs/mikro/pull/463))
- **boards:** build leaner board images by default ([#462](https://github.com/mikrojs/mikro/pull/462))
- **boards:** ship generic boards from boards config in mikro package ([#461](https://github.com/mikrojs/mikro/pull/461))
- **cli:** let prebuilt firmware use all of a larger flash chip ([#456](https://github.com/mikrojs/mikro/pull/456))
- **firmware:** find @mikrojs/firmware with find_package ([#455](https://github.com/mikrojs/mikro/pull/455))
- **firmware:** board packages w/prebuilt firmware images ([#453](https://github.com/mikrojs/mikro/pull/453))
- **create-mikro:** add `--firmware` for apps with custom firmware ([#450](https://github.com/mikrojs/mikro/pull/450))
- **cli:** add mikro idf and mikro fw pack for custom firmware ([#449](https://github.com/mikrojs/mikro/pull/449))
- **firmware:** compile C/C++ native modules into custom firmware ([#446](https://github.com/mikrojs/mikro/pull/446))
- **cli:** write mikro build output to .mikro/build by default ([#445](https://github.com/mikrojs/mikro/pull/445))
- **cli:** show radios and free heap when a device connects ([#442](https://github.com/mikrojs/mikro/pull/442))

### Bug fixes

- **udp:** start the network stack on bind instead of aborting ([#490](https://github.com/mikrojs/mikro/pull/490))
- **native:** keep TextEncoder output past an embedded NUL ([#484](https://github.com/mikrojs/mikro/pull/484))
- **native:** stop skipping intervals past the due cap, drop dead code ([#469](https://github.com/mikrojs/mikro/pull/469))
- **firmware:** list types first in published exports for publint ([#467](https://github.com/mikrojs/mikro/pull/467))
- **cli:** load the native addon lazily so fw list runs in CI ([#465](https://github.com/mikrojs/mikro/pull/465))
- **ci:** make firmware builds hit the ccache ([#458](https://github.com/mikrojs/mikro/pull/458))
- **esp32:** run mikro-fw through pnpm instead of npx ([#454](https://github.com/mikrojs/mikro/pull/454))
- **cli:** make ota snapshot builds report the snapshot version ([#452](https://github.com/mikrojs/mikro/pull/452))
- **cli:** stop frame parser stalling on a CR before a tiny frame ([#451](https://github.com/mikrojs/mikro/pull/451))
- **types:** type import.meta's url, main and path fields + typecheck fix ([#443](https://github.com/mikrojs/mikro/pull/443))
- **kv:** delete() no longer returns WriteFailed on a missing key ([#440](https://github.com/mikrojs/mikro/pull/440))
- **kv:** keep RTC values if write fails due to storage full ([#438](https://github.com/mikrojs/mikro/pull/438))

### Performance

- **flash:** write only the flash sectors that change on a reflash ([#494](https://github.com/mikrojs/mikro/pull/494))
- **native:** keep only file name and line in CHECK strings ([#492](https://github.com/mikrojs/mikro/pull/492))
- **test:** port the test runner to C ([#491](https://github.com/mikrojs/mikro/pull/491))
- **firmware:** route the JS heap to PSRAM only when PSRAM is present ([#487](https://github.com/mikrojs/mikro/pull/487))
- **deploy:** batch file checks and skip unchanged env vars ([#486](https://github.com/mikrojs/mikro/pull/486))
- **native:** cut the memory peak when reading a fetch body ([#485](https://github.com/mikrojs/mikro/pull/485))
- **native:** cache property lookups in Result, inspect and observables ([#480](https://github.com/mikrojs/mikro/pull/480))
- **firmware:** release classic BT controller memory at boot on ESP32 ([#479](https://github.com/mikrojs/mikro/pull/479))
- **native:** let the event loop sleep until work arrives ([#475](https://github.com/mikrojs/mikro/pull/475))
- sleep between ticks while the runtime is idle ([#472](https://github.com/mikrojs/mikro/pull/472))
- **cli:** cut CPU in serial reads, REPL output and port rescans ([#471](https://github.com/mikrojs/mikro/pull/471))
- **cli:** load only the dispatched command at startup ([#468](https://github.com/mikrojs/mikro/pull/468))

### Other

- **boards:** type image and generic board configs as exclusive ([#495](https://github.com/mikrojs/mikro/pull/495))
- **native:** drop atom fallbacks never called ([#482](https://github.com/mikrojs/mikro/pull/482))
- **cli:** limit `mikro flash --from` to archive URLs ([#474](https://github.com/mikrojs/mikro/pull/474))
- **boards:** point ESP32 boards without PSRAM at the image without BLE ([975fa35](https://github.com/mikrojs/mikro/commit/975fa35c7ae1c10b92c7338b6e79ea70bdb3c4a3))
- **firmware:** skip install scripts in the setup job, which only runs fw list ([36c9543](https://github.com/mikrojs/mikro/commit/36c9543a1b1bf973cadfb489dd03be467132be42))
- **firmware:** replace chips.json with a CHIPS constant ([#464](https://github.com/mikrojs/mikro/pull/464))
- **deps:** update pnpm to v12.6.0 ([#425](https://github.com/mikrojs/mikro/pull/425))
- **deps:** update pnpm/setup action to v3 ([#436](https://github.com/mikrojs/mikro/pull/436))
- **boards:** generic esp32s3 firmware uses octal PSRAM, not quad ([#457](https://github.com/mikrojs/mikro/pull/457))
- **native:** drop package bytecode builtins for now ([#448](https://github.com/mikrojs/mikro/pull/448))
- **cli:** stop EntryGate JSON error test depending on temp path length ([#447](https://github.com/mikrojs/mikro/pull/447))
- **platform:** require get_device_id ([#444](https://github.com/mikrojs/mikro/pull/444))

## 0.21.0 (2026-09-21)

### Breaking changes

- replace constructors and begin() with factories ([#387](https://github.com/mikrojs/mikro/pull/387))
- **gpio:** replace mikro/pin with GPIO instances ([#385](https://github.com/mikrojs/mikro/pull/385))

### Features

- **cli:** resolve package imports at build time instead of device ([#437](https://github.com/mikrojs/mikro/pull/437))
- **cli:** make firmware report and gate deploys on features ([#431](https://github.com/mikrojs/mikro/pull/431))
- **firmware:** grow app filesystem to available partition size ([#434](https://github.com/mikrojs/mikro/pull/434))
- **cli:** report packages the build deploys more than once ([#402](https://github.com/mikrojs/mikro/pull/402))
- **result:** make the orPanic message optional ([#386](https://github.com/mikrojs/mikro/pull/386))
- **observable:** add state() and a full operator set ([#383](https://github.com/mikrojs/mikro/pull/383))

### Bug fixes

- **create-mikro:** improve error logging in scaffolded projects ([#435](https://github.com/mikrojs/mikro/pull/435))
- **deploy:** report a full app storage instead of ENOENT ([#433](https://github.com/mikrojs/mikro/pull/433))
- **cli:** show flash confirmation after device compat check ([#430](https://github.com/mikrojs/mikro/pull/430))
- **native:** keep hardware handles alive until end() ([#428](https://github.com/mikrojs/mikro/pull/428))
- **firmware:** get the on-device test suite running again ([#427](https://github.com/mikrojs/mikro/pull/427))
- **repl:** clear the eval spinner on any MSG_READY ([#426](https://github.com/mikrojs/mikro/pull/426))
- **cli:** report expected failures as UserError instead of a stack trace ([#423](https://github.com/mikrojs/mikro/pull/423))
- **cli:** report a missing entry file as an error ([#421](https://github.com/mikrojs/mikro/pull/421))
- **pwm:** end() settles a running fade without printing an error ([#420](https://github.com/mikrojs/mikro/pull/420))
- **wifi:** dispatch events over a snapshot of the listeners ([#419](https://github.com/mikrojs/mikro/pull/419))
- **uart:** refuse a port that is in use before changing its settings ([#418](https://github.com/mikrojs/mikro/pull/418))
- **cli:** report a busy or vanished serial port in one line ([#417](https://github.com/mikrojs/mikro/pull/417))
- **native:** keep class IDs unique across runtimes in one process ([#415](https://github.com/mikrojs/mikro/pull/415))
- **cli:** resolve the build log level the same way in every mode ([#413](https://github.com/mikrojs/mikro/pull/413))
- **cli:** print one line instead of a stack trace when esptool fails ([#406](https://github.com/mikrojs/mikro/pull/406))
- **cli:** deploy symlinked packages where the device resolves them ([#403](https://github.com/mikrojs/mikro/pull/403))
- **deploy:** redeploy when the build only removes files ([#401](https://github.com/mikrojs/mikro/pull/401))
- **cli:** prevent same package from being deployed twice in linked workspaces ([#398](https://github.com/mikrojs/mikro/pull/398))
- **timers:** make intervals drift-free ([#381](https://github.com/mikrojs/mikro/pull/381))
- **deps:** add `@optique` packages to catalog, update to v1.2.5 ([#371](https://github.com/mikrojs/mikro/pull/371))
- **ota:** stop a failed nvs read from handing back the retry budget ([#369](https://github.com/mikrojs/mikro/pull/369))
- **ota:** keep a decline record in case nvs read fails ([#370](https://github.com/mikrojs/mikro/pull/370))
- **kv:** stop a throwing read handler from deleting stored data ([#368](https://github.com/mikrojs/mikro/pull/368))
- improve error logging pattern ([#367](https://github.com/mikrojs/mikro/pull/367))
- **runtime:** report failing imports instead of silently hanging ([#365](https://github.com/mikrojs/mikro/pull/365))

### Other

- **gpio:** stop rooting DigitalIn handles twice ([#429](https://github.com/mikrojs/mikro/pull/429))
- **native:** make host test scratch dirs under TMPDIR, not /tmp ([#416](https://github.com/mikrojs/mikro/pull/416))
- **deps:** update dependency wrangler to v4.135.0 ([#411](https://github.com/mikrojs/mikro/pull/411))
- **deps:** update dependency wrangler to v4.134.0 ([#409](https://github.com/mikrojs/mikro/pull/409))
- **deps:** update dependency vite to v8.3.0 ([#407](https://github.com/mikrojs/mikro/pull/407))
- **deps:** update dependency vitepress-plugin-llms to v1.14.0 ([#408](https://github.com/mikrojs/mikro/pull/408))
- **deps:** update dependency knip to v6.37.0 ([#404](https://github.com/mikrojs/mikro/pull/404))
- **deps:** update dependency @optique/run to v1.3.0 ([#400](https://github.com/mikrojs/mikro/pull/400))
- **deps:** update dependency open to v11.0.4 ([#393](https://github.com/mikrojs/mikro/pull/393))
- **deps:** update dependency @optique/core to v1.3.0 ([#399](https://github.com/mikrojs/mikro/pull/399))
- **deps:** update vitest monorepo to v5.0.1 ([#396](https://github.com/mikrojs/mikro/pull/396))
- **deps:** update dependency @clack/prompts to v1.8.1 ([#397](https://github.com/mikrojs/mikro/pull/397))
- **deps:** update dependency vue to v3.5.43 ([#395](https://github.com/mikrojs/mikro/pull/395))
- **deps:** update dependency prettier to v3.9.8 ([#394](https://github.com/mikrojs/mikro/pull/394))
- **deps:** update dependency lefthook to v2.1.14 ([#392](https://github.com/mikrojs/mikro/pull/392))
- **deps:** update pnpm/setup digest to 84cb39b ([#377](https://github.com/mikrojs/mikro/pull/377))
- **deps:** update dependency @types/node to v24.13.5 ([#390](https://github.com/mikrojs/mikro/pull/390))
- **deps:** update dependency eslint-plugin-package-json to v1.8.1 ([#391](https://github.com/mikrojs/mikro/pull/391))
- **deps:** update pnpm to v12.4.2 ([#389](https://github.com/mikrojs/mikro/pull/389))
- **deps:** update pnpm to v12.4.1 ([#384](https://github.com/mikrojs/mikro/pull/384))
- **deps:** update dependency oxfmt to ^0.68.0 ([#388](https://github.com/mikrojs/mikro/pull/388))
- **deps:** update zizmorcore/zizmor-action action to v0.6.4 ([#382](https://github.com/mikrojs/mikro/pull/382))
- add heap memory snapshots for esp32 ([#380](https://github.com/mikrojs/mikro/pull/380))
- **deps:** update dependency oxfmt to ^0.67.0 ([#379](https://github.com/mikrojs/mikro/pull/379))
- consolidate pnpm and node setup with pnpm/setup v2 action ([#376](https://github.com/mikrojs/mikro/pull/376))
- **deps:** update dependencies and actions to latest ([#372](https://github.com/mikrojs/mikro/pull/372))
- exclude submodule dependencies from taze version checking ([#374](https://github.com/mikrojs/mikro/pull/374))

## 0.20.1 (2026-09-05)

### Features

- **firmware:** enable custom firmware to disable WiFi stack ([#363](https://github.com/mikrojs/mikro/pull/363))

## 0.20.0 (2026-09-05)

### Breaking changes

- **ota:** drop the step primitives report() and settle() subsume ([#355](https://github.com/mikrojs/mikro/pull/355))

### Features

- **dev:** census the retained heap of importing each builtin ([#362](https://github.com/mikrojs/mikro/pull/362))
- **watchdog:** add watchdog support ([#359](https://github.com/mikrojs/mikro/pull/359))
- **ota:** let own-transport clients report a declined offer ([#353](https://github.com/mikrojs/mikro/pull/353))

### Bug fixes

- **test:** keep the boot gate steady across a memReserved change ([#361](https://github.com/mikrojs/mikro/pull/361))
- **test:** measure retained heap per suite ([#360](https://github.com/mikrojs/mikro/pull/360))
- **repl:** keep serving through the panic grace window ([#358](https://github.com/mikrojs/mikro/pull/358))
- resume device when runtime pause times out during deploy ([#356](https://github.com/mikrojs/mikro/pull/356))

### Other

- **e2e:** update heap snapshots after memory optimization ([#357](https://github.com/mikrojs/mikro/pull/357))

## 0.19.0 (2026-08-30)

### Breaking changes

- **cli:** key heap snapshots by chip and tolerate small drift ([#347](https://github.com/mikrojs/mikro/pull/347))

### Features

- **schema:** make the DSL native to cut heap and check bounds on device ([#352](https://github.com/mikrojs/mikro/pull/352))
- gate features on both silicon and compiled stack ([#346](https://github.com/mikrojs/mikro/pull/346))
- schema annotations ([#344](https://github.com/mikrojs/mikro/pull/344))
- **ota:** fold the own-transport check-in into report() and settle() ([c8ae3dc](https://github.com/mikrojs/mikro/commit/c8ae3dcaa175928b2a1516b74ea1e0259f64e262))

### Bug fixes

- **firmware:** memReserved guardrails and measured heap diagnostics ([#350](https://github.com/mikrojs/mikro/pull/350))
- **test:** fail on beforeAll errors and tweak e2e memory gates ([#348](https://github.com/mikrojs/mikro/pull/348))
- **ota:** make watch() error on an un-enrolled device ([#345](https://github.com/mikrojs/mikro/pull/345))
- **firmware:** fsync log-file flushes so they survive a crash and read back live ([324b510](https://github.com/mikrojs/mikro/commit/324b510a42a2d9da0928aeeb4ec5b375d160a3a5))

### Performance

- **native:** port http request/helpers and wifi builtins to c++ ([#349](https://github.com/mikrojs/mikro/pull/349))
- **native:** drop the per-allocation size header on ESP32 ([b229c0b](https://github.com/mikrojs/mikro/commit/b229c0b3d9b35795c86a30a17ce53e62dada2f7e))
- **firmware:** allocate log-file buffers only when logging is configured ([122ff22](https://github.com/mikrojs/mikro/commit/122ff22fd44ef130ad187546851a70ccf0c0ce8d))
- **firmware:** allocate test-supervisor scratch only during test runs ([3257c77](https://github.com/mikrojs/mikro/commit/3257c776a0405dcce365cadfe7031a975a8e2a81))
- **firmware:** make assert() silent to unpin its strings from RAM ([c77a687](https://github.com/mikrojs/mikro/commit/c77a687a7500232f29d175c1737d0f7608d0c412))
- **firmware:** drop the extra WiFi IRAM optimization ([12e0a0d](https://github.com/mikrojs/mikro/commit/12e0a0dcf3491df15e4b3c9263a0224d529b539c))
- **firmware:** run the WiFi modem-sleep RX path from flash ([6f7204d](https://github.com/mikrojs/mikro/commit/6f7204d8b4b583e67b847299b5a172983f33b673))

### Other

- **ota:** copy edits ([#351](https://github.com/mikrojs/mikro/pull/351))
- **repo:** record the heap-accounting change and refresh the optimize skill ([dbb72cd](https://github.com/mikrojs/mikro/commit/dbb72cd82be888c6e2236772f4835c4ca244a7cd))
- **repo:** cover the modem-sleep wake path and the file logger ([5220dbd](https://github.com/mikrojs/mikro/commit/5220dbdf5eb89dcdaa167602db1bf00d78061015))
- stop cold-start suites timing out under concurrent load ([#340](https://github.com/mikrojs/mikro/pull/340))

## 0.18.2 (2026-08-27)

### Features

- **ota:** let an own-transport client deliver device config ([#337](https://github.com/mikrojs/mikro/pull/337))

### Bug fixes

- **firmware:** require esp-idf 6.1 ([#339](https://github.com/mikrojs/mikro/pull/339))
- **native:** stop modules sharing data slots across runtimes ([#335](https://github.com/mikrojs/mikro/pull/335))

### Other

- **deps:** upgrade quickjs-ng to v0.16.2 ([#336](https://github.com/mikrojs/mikro/pull/336))

## 0.18.1 (2026-08-25)

### Features

- **ota:** app-defined device config ([#334](https://github.com/mikrojs/mikro/pull/334))
- **schema:** annotations, applyDefaults, and config helpers ([#332](https://github.com/mikrojs/mikro/pull/332))

### Bug fixes

- **http:** report heap figures in fetch connect errors ([#333](https://github.com/mikrojs/mikro/pull/333))
- **kv:** distinguish absent keys from failed reads ([#330](https://github.com/mikrojs/mikro/pull/330))
- **firmware:** stop repeated TLS handshakes running out of memory ([#329](https://github.com/mikrojs/mikro/pull/329))
- **native:** bound CBOR string spans against the buffer end ([#326](https://github.com/mikrojs/mikro/pull/326))
- **native:** reject truncated CBOR containers ([#325](https://github.com/mikrojs/mikro/pull/325))
- **native:** stop inspect leaving getter exceptions pending ([#323](https://github.com/mikrojs/mikro/pull/323))
- **fs:** flush before fstat so File.stat sees unflushed writes ([#322](https://github.com/mikrojs/mikro/pull/322))
- **native:** render symbol descriptions without leaving an exception ([#321](https://github.com/mikrojs/mikro/pull/321))
- **native:** resolve relative imports from root-level main modules ([#320](https://github.com/mikrojs/mikro/pull/320))

### Other

- **ota:** corrupt the unpack fixture by xor so the flip cannot be no-op ([#331](https://github.com/mikrojs/mikro/pull/331))
- **repo:** add coverage:lib:open for browsing the html coverage report ([#328](https://github.com/mikrojs/mikro/pull/328))
- **native:** add host test suite for the portable library ([#327](https://github.com/mikrojs/mikro/pull/327))
- raise vitest timeouts for flaky tests under full-suite load ([#324](https://github.com/mikrojs/mikro/pull/324))
- **native:** C++ coverage gate, OOM injection harness, sanitizer CI ([#319](https://github.com/mikrojs/mikro/pull/319))
- drop vendored generic skills ([#318](https://github.com/mikrojs/mikro/pull/318))
- improve writing, add ai disclosure ([#316](https://github.com/mikrojs/mikro/pull/316))

## 0.18.0 (2026-08-12)

### Breaking changes

- **quickjs:** upgrade quickjs-ng to v0.16.0 ([53364c3](https://github.com/mikrojs/mikro/commit/53364c374f850b6734b9ffff5a4848e77ee4bdff))

### Features

- **firmware:** show quickjs-ng version in the boot banner ([3b75d1b](https://github.com/mikrojs/mikro/commit/3b75d1be4d7f6c046659d8ffd49012f7d2a59d97))
- **wifi:** default the DHCP hostname to the device's name ([#293](https://github.com/mikrojs/mikro/pull/293))

### Bug fixes

- **native:** release what a producer acquired when its setup throws ([#311](https://github.com/mikrojs/mikro/pull/311))
- **native:** panic on every uncaught error, not just rejected promises ([36f6880](https://github.com/mikrojs/mikro/commit/36f688044f97a6710a1ecb9ca434fd973cedcfb1))
- **observable:** correct the documented error semantics ([706bd4c](https://github.com/mikrojs/mikro/commit/706bd4c53179b483db92597e85b4deecd3ffcaf4))
- **firmware:** grow the Xtensa main-task stack for quickjs-ng 0.16 frame sizes ([98bc191](https://github.com/mikrojs/mikro/commit/98bc1913b1241cc919c813b8b998e45c4de5ed99))
- **quickjs:** shrink the arena allocator to fit small heaps ([3ad3e0f](https://github.com/mikrojs/mikro/commit/3ad3e0f3366b52b3387df04139e0bbad58409e86))
- **native:** escalate unschedulable observable panics instead of dropping them ([c0cd920](https://github.com/mikrojs/mikro/commit/c0cd9205a1f124ea3cd9be6700af2e8c023ec5c9))
- **native:** free the addTeardown atom leaked on every multicast subscribe ([58fa10d](https://github.com/mikrojs/mikro/commit/58fa10d7a3c9794f2d9188e2d2c2de42326390d3))
- various build hygiene fixes ([#304](https://github.com/mikrojs/mikro/pull/304))
- **quickjs:** guard the configure-time patch sync for CMake script mode ([#301](https://github.com/mikrojs/mikro/pull/301))
- **quickjs:** cap GC threshold re-arm at the memory limit ([#297](https://github.com/mikrojs/mikro/pull/297))

### Performance

- **firmware:** reclaim the esp32 stack bump the trampoline made moot ([69bc288](https://github.com/mikrojs/mikro/commit/69bc288331a66767b2727a08ccb85e31e12ece72))
- **native:** trampoline observable dispatch to O(1) stack per delivery ([d4560d0](https://github.com/mikrojs/mikro/commit/d4560d0103b56a28d7d073a975229abd950cef56))
- **quickjs:** free module init bytecode once evaluation completes ([#298](https://github.com/mikrojs/mikro/pull/298))
- **firmware:** define NDEBUG for quickjs to drop per-string debug overhead ([#296](https://github.com/mikrojs/mikro/pull/296))
- **native:** preallocate module file buffer to avoid 1.5x growth peak ([#295](https://github.com/mikrojs/mikro/pull/295))

### Other

- **deps:** update dependency tar to v7.5.21 [security] ([#312](https://github.com/mikrojs/mikro/pull/312))
- **site:** fix broken links and contradictory error-handling guidance ([6cadfa8](https://github.com/mikrojs/mikro/commit/6cadfa839930cc7b315c413818a64926f0443f6c))
- update heap baselines ([37c0da4](https://github.com/mikrojs/mikro/commit/37c0da49f9ccd294b278e64eaf71a3426f1db778))
- **native:** mark consumed rejections handled via JS_PromiseMarkAsHandled ([a01c7b6](https://github.com/mikrojs/mikro/commit/a01c7b6fa1104bc0ebfe178c14c53750d60d1886))
- **ota:** drop bytecode version as build key ([#303](https://github.com/mikrojs/mikro/pull/303))
- **cli:** stop the git fixture from hitting the real repo under hooks ([#302](https://github.com/mikrojs/mikro/pull/302))
- **quickjs:** apply the patch series at CMake configure time ([#299](https://github.com/mikrojs/mikro/pull/299))

## 0.17.0 (2026-07-28)

### Breaking changes

- **kv:** reserve the mik.sys NVS namespace for runtime state ([#274](https://github.com/mikrojs/mikro/pull/274))

### Features

- **cli:** refuse mikro flash overwriting custom firmware ([#292](https://github.com/mikrojs/mikro/pull/292))
- **ota:** install deploys at fresh boot ([#290](https://github.com/mikrojs/mikro/pull/290))
- **ota:** provide ota client from 'mikro/ota/client' ([#289](https://github.com/mikrojs/mikro/pull/289))
- **releaser:** keep 0.x features a patch bump ([#288](https://github.com/mikrojs/mikro/pull/288))
- **ota:** unify command output and stop stray build tarballs ([#286](https://github.com/mikrojs/mikro/pull/286))
- **ota:** show the setup login code before opening the browser ([#285](https://github.com/mikrojs/mikro/pull/285))
- **ota:** record source repository and commit on registry builds ([#282](https://github.com/mikrojs/mikro/pull/282))
- **ota:** release channels ([#278](https://github.com/mikrojs/mikro/pull/278))
- **ota:** generate a dev version with --snapshot ([#277](https://github.com/mikrojs/mikro/pull/277))
- **ota:** over-the-air app build updates ([#276](https://github.com/mikrojs/mikro/pull/276))
- **cli:** offer to re-run the original command after reflashing ([#266](https://github.com/mikrojs/mikro/pull/266))

### Bug fixes

- **firmware:** don't freeze the resolved partitions.csv path into sdkconfig ([#291](https://github.com/mikrojs/mikro/pull/291))
- **ota:** start polling for setup complete immediately ([#287](https://github.com/mikrojs/mikro/pull/287))
- **cli:** clarify firmware-mismatch prompt and allow aborting a flash ([#280](https://github.com/mikrojs/mikro/pull/280))
- **docs:** keep the ota release command inline so the site builds ([#279](https://github.com/mikrojs/mikro/pull/279))
- **firmware:** revive the on-device test suite after the mikro rename ([#275](https://github.com/mikrojs/mikro/pull/275))
- **releaser:** derive changelog range from version bump commit ([#263](https://github.com/mikrojs/mikro/pull/263))

### Other

- **ota:** order snapshot versions by build time ([#284](https://github.com/mikrojs/mikro/pull/284))
- **ota:** order snapshot versions by build time ([#283](https://github.com/mikrojs/mikro/pull/283))
- **ota:** rename device credential to update key ([#281](https://github.com/mikrojs/mikro/pull/281))
- **deps:** update dependency acorn to v8.17.0 ([#272](https://github.com/mikrojs/mikro/pull/272))
- **deps:** update dependency @types/node to v24.13.3 ([#271](https://github.com/mikrojs/mikro/pull/271))
- **deps:** update dependency @shikijs/vitepress-twoslash to v4.3.1 ([#270](https://github.com/mikrojs/mikro/pull/270))
- **firmware:** recommend esp-idf 6.0.2 installs to match CI ([#269](https://github.com/mikrojs/mikro/pull/269))
- **deps:** update espressif/idf docker tag to v6.0.2 ([#265](https://github.com/mikrojs/mikro/pull/265))
- **deps:** update dependency vue to v3.5.40 ([#264](https://github.com/mikrojs/mikro/pull/264))
- **deps:** update dependency vitepress-plugin-llms to v1.13.3 ([#260](https://github.com/mikrojs/mikro/pull/260))
- **deps:** update dependency npm-run-all2 to v9.0.2 ([#259](https://github.com/mikrojs/mikro/pull/259))

## 0.16.0 (2026-07-18)

### Breaking changes

- **wifi:** configure txPower on connect, power radio down on disconnect ([#250](https://github.com/mikrojs/mikro/pull/250))

### Bug fixes

- **cli:** root the deploy tree at the entry's top-level dir ([#258](https://github.com/mikrojs/mikro/pull/258))

### Other

- **deps:** update actions/cache digest to caa2961 ([#252](https://github.com/mikrojs/mikro/pull/252))
- **deps:** update actions/setup-node digest to 2499707 ([#253](https://github.com/mikrojs/mikro/pull/253))
- **deps:** update pnpm/action-setup digest to 0ebf471 ([#254](https://github.com/mikrojs/mikro/pull/254))
- **deps:** update dependency lefthook to v2.1.10 ([#257](https://github.com/mikrojs/mikro/pull/257))
- **deps:** update dependency vite to v8.0.16 [security] ([#249](https://github.com/mikrojs/mikro/pull/249))
- **deps:** update dependency @swc/core to v1.15.43 ([#256](https://github.com/mikrojs/mikro/pull/256))
- **deps:** update dependency esbuild to v0.28.1 [security] ([#231](https://github.com/mikrojs/mikro/pull/231))
- **deps:** update dependency semver to v7.8.5 ([#226](https://github.com/mikrojs/mikro/pull/226))
- **deps:** update react monorepo ([#204](https://github.com/mikrojs/mikro/pull/204))
- **deps:** update dependency eslint-plugin-package-json to v1.6.0 ([#206](https://github.com/mikrojs/mikro/pull/206))
- **deps:** update vitest monorepo to v4.1.10 ([#200](https://github.com/mikrojs/mikro/pull/200))
- **deps:** update dependency @sveltejs/acorn-typescript to v1.0.11 ([#255](https://github.com/mikrojs/mikro/pull/255))
- **deps:** update dependency tsx to v4.23.1 ([#195](https://github.com/mikrojs/mikro/pull/195))
- **deps:** update actions/checkout digest to df4cb1c ([#208](https://github.com/mikrojs/mikro/pull/208))
- **deps:** update dependency @clack/prompts to v1.7.0 ([#213](https://github.com/mikrojs/mikro/pull/213))
- **deps:** update dependency type-fest to v5.8.0 ([#198](https://github.com/mikrojs/mikro/pull/198))
- **deps:** update typescript-eslint monorepo to v8.64.0 ([#205](https://github.com/mikrojs/mikro/pull/205))

## 0.15.0 (2026-06-14)

### Breaking changes

- **native:** scope `native:` module names to their owning package ([#243](https://github.com/mikrojs/mikro/pull/243))

### Features

- **i2s:** add I2S audio module for mic capture and playback ([#246](https://github.com/mikrojs/mikro/pull/246))

### Bug fixes

- **native:** export runtime/i2s/types from the published package ([#248](https://github.com/mikrojs/mikro/pull/248))
- **firmware:** stop spi/uart/i2c write over-reading buffer views ([#247](https://github.com/mikrojs/mikro/pull/247))
- **cli:** treat native: specifiers as firmware builtins in the tracer ([#245](https://github.com/mikrojs/mikro/pull/245))
- **release:** apply quickjs patches before packing tarball ([#242](https://github.com/mikrojs/mikro/pull/242))
- **repl:** echo input immediately instead of waiting on device timing ([#240](https://github.com/mikrojs/mikro/pull/240))

### Other

- **drivers:** use a publishable `@my-scope` single-package example ([#244](https://github.com/mikrojs/mikro/pull/244))

## 0.14.0 (2026-06-13)

### Features

- **docs:** publish llms.txt for AI coding assistants ([#230](https://github.com/mikrojs/mikro/pull/230))
- **cli:** offer to reflash incompatible device firmware ([#227](https://github.com/mikrojs/mikro/pull/227))

### Bug fixes

- **firmware:** fix external build issues ([#229](https://github.com/mikrojs/mikro/pull/229))
- **native:** keep '/*' out of a block comment ([#239](https://github.com/mikrojs/mikro/pull/239))
- **releaser:** order prerelease versions by publish time ([#236](https://github.com/mikrojs/mikro/pull/236))
- **firmware:** make third-party driver packages work in custom firmware builds ([#235](https://github.com/mikrojs/mikro/pull/235))
- **cli:** keep reflash prompt hints from reading as a menu ([#234](https://github.com/mikrojs/mikro/pull/234))
- **firmware:** pick up version changes without a clean build ([#233](https://github.com/mikrojs/mikro/pull/233))
- **cli:** don't flag identical prerelease firmware as incompatible ([#232](https://github.com/mikrojs/mikro/pull/232))
- **wifi:** refuse start under low heap instead of PHY abort ([#225](https://github.com/mikrojs/mikro/pull/225))
- **firmware:** guard MIK_InitPromise OOM to avoid gc_decref double-free ([#224](https://github.com/mikrojs/mikro/pull/224))

### Other

- **release:** mint the App token before release-PR guard ([#238](https://github.com/mikrojs/mikro/pull/238))
- **release:** guard the release PR from being merged mid-regeneration ([#237](https://github.com/mikrojs/mikro/pull/237))
- **repo:** drop leftover CommonJS require() ([#228](https://github.com/mikrojs/mikro/pull/228))
- **deps:** update dependency prettier to v3.8.4 ([#222](https://github.com/mikrojs/mikro/pull/222))

## 0.13.0 (2026-06-11)

### Features

- **examples:** enable log file in every example ([#219](https://github.com/mikrojs/mikro/pull/219))
- **logs:** add `mikro logs reset` to clear on-device log files ([#209](https://github.com/mikrojs/mikro/pull/209))
- **native:** expose last reset reason via sys.resetReason ([5df308f](https://github.com/mikrojs/mikro/commit/5df308f209d6361084b14de1ccf1dbd925d0ee14))

### Bug fixes

- **http:** name out-of-memory when an alloc-class TLS error surfaces ([#220](https://github.com/mikrojs/mikro/pull/220))
- **native:** keep cycle GC and the idle task alive through long job storms ([#216](https://github.com/mikrojs/mikro/pull/216))
- **native:** ship abort polyfill as precompiled bytecode ([#217](https://github.com/mikrojs/mikro/pull/217))
- **cli:** make `mikro test` survive slow devices and missing results ([#215](https://github.com/mikrojs/mikro/pull/215))
- **native:** unbreak the simulator after the quickjs-ng v0.15 upgrade ([#214](https://github.com/mikrojs/mikro/pull/214))
- **repl:** follow device by USB serial across port changes on reconnect ([#212](https://github.com/mikrojs/mikro/pull/212))
- **native:** defer unhandled-rejection reporting to end of turn ([05e10f8](https://github.com/mikrojs/mikro/commit/05e10f8c5fe3df793db89e317e2c0677e1437ef4))

### Other

- **deps:** update dependency oxfmt to ^0.53.0 ([#201](https://github.com/mikrojs/mikro/pull/201))
- refresh esp32-optimize and correct binaryObjectSize ([#221](https://github.com/mikrojs/mikro/pull/221))
- **e2e:** fit the suite on esp32c3's ~172KB JS heap ([#218](https://github.com/mikrojs/mikro/pull/218))
- **deps:** update pnpm to v11.5.3 ([#207](https://github.com/mikrojs/mikro/pull/207))
- **deps:** update dependency wrangler to v4.96.0 ([#202](https://github.com/mikrojs/mikro/pull/202))

## 0.12.0 (2026-06-01)

### Breaking changes

- **firmware:** read the device id from the base MAC ([#191](https://github.com/mikrojs/mikro/pull/191))

### Features

- **test:** report per-suite memory used and OOM margin ([#197](https://github.com/mikrojs/mikro/pull/197))
- **cli:** read devices on mismatched firmware for post-mortem ([#194](https://github.com/mikrojs/mikro/pull/194))
- **firmware:** show the device id in the boot banner ([#190](https://github.com/mikrojs/mikro/pull/190))
- add support for http/server ([#187](https://github.com/mikrojs/mikro/pull/187))
- **cli:** support device aliases ([#188](https://github.com/mikrojs/mikro/pull/188))

### Bug fixes

- **repl:** don't reboot the device on a REPL eval error ([#189](https://github.com/mikrojs/mikro/pull/189))

### Other

- **deps:** update dependency knip to v6.15.0 ([#196](https://github.com/mikrojs/mikro/pull/196))
- **docs:** deploy docs from CI, gate production on stable releases ([#193](https://github.com/mikrojs/mikro/pull/193))
- **cli:** document device aliases and naming ([#192](https://github.com/mikrojs/mikro/pull/192))
- **paths:** resolve per-user cache/config dirs via env-paths ([5276449](https://github.com/mikrojs/mikro/commit/5276449e76ea4330044a22e686d8f0ccd81ddb00))

## 0.11.0 (2026-05-31)

### Features

- **create:** accept human-friendly project names by slugifying ([#183](https://github.com/mikrojs/mikro/pull/183))

### Other

- **deps:** replace `@vercel/detect-agent` with std-env ([#184](https://github.com/mikrojs/mikro/pull/184))
- **deps:** update dependency eslint-plugin-package-json to v1.2.0 ([#159](https://github.com/mikrojs/mikro/pull/159))
- **deps:** update dependency node-addon-api to v8.8.0 ([#146](https://github.com/mikrojs/mikro/pull/146))
- **deps:** update dependency eslint to v10.4.1 ([#176](https://github.com/mikrojs/mikro/pull/176))
- **deps:** update dependency ink to v7.0.5 ([#177](https://github.com/mikrojs/mikro/pull/177))
- **deps:** update dependency @clack/prompts to v1.5.0 ([#170](https://github.com/mikrojs/mikro/pull/170))
- **deps:** update dependency npm-run-all2 to v9 ([0845c05](https://github.com/mikrojs/mikro/commit/0845c051dc324227dea4e7af5dde364fb7ce3ba2))
- **deps:** catalog vitest pair and pin react-hooks to stable ([ed86aae](https://github.com/mikrojs/mikro/commit/ed86aae79e0b4a9b7a61d78fb5548bc81fdbfe23))
- **create:** drop broken `cd my-*` follow-ups after create ([9e69d7f](https://github.com/mikrojs/mikro/commit/9e69d7f9a1bf78b92b2c7ccf653b5fe091e0e805))
- rename mikrojs to mikro throughout documentation and examples ([846a139](https://github.com/mikrojs/mikro/commit/846a139fb44230b121427041e2902bc9896f6b54))
- add npmx package link to social nav ([d46eda0](https://github.com/mikrojs/mikro/commit/d46eda035195e83b394c8edf6e28659987c2cc0c))

## 0.10.0 (2026-05-30)

### Breaking changes

- **mikro:** rename mikrojs package to mikro ([c6b643a](https://github.com/mikrojs/mikro/commit/c6b643af03cd0fcc528c48a4cc2ae21493fa4f1f))

### Bug fixes

- **cli:** silence node strip-types ExperimentalWarning in output ([#174](https://github.com/mikrojs/mikro/pull/174))

### Other

- **ci:** publish release PR previews to the `next` dist-tag ([#175](https://github.com/mikrojs/mikro/pull/175))
- **scripts:** make trust-setup declarative ([#173](https://github.com/mikrojs/mikro/pull/173))
- **create-mikrojs:** re-add as thin alias for create-mikro ([91f151f](https://github.com/mikrojs/mikro/commit/91f151f001036604d5074456fc4d434fdabc3f71))
- **mikrojs:** re-add as deprecation stub pointing to mikro ([a2dcc08](https://github.com/mikrojs/mikro/commit/a2dcc084014d2601026d420c2d59a2dd8ac16e79))

## 0.9.0 (2026-05-30)

### Breaking changes

- **native:** replace import.meta.unload with withDisposableModule() ([#164](https://github.com/mikrojs/mikro/pull/164))
- **cli:** rename env flags to --env-file/--no-auto-env ([#157](https://github.com/mikrojs/mikro/pull/157))
- **native:** support deep-sleep on panic ([#155](https://github.com/mikrojs/mikro/pull/155))

### Features

- **mikrojs:** export shared tsconfig base as mikrojs/tsconfig ([#169](https://github.com/mikrojs/mikro/pull/169))
- **eslint-plugin:** add no-bigint rule for the runtime's missing intrinsic ([#165](https://github.com/mikrojs/mikro/pull/165))
- **analyze-imports:** bump ecmaVersion from 2025 to 2026 in parser config ([#162](https://github.com/mikrojs/mikro/pull/162))
- **cli:** support per-environment overrides in mikro.config.ts ([#158](https://github.com/mikrojs/mikro/pull/158))

### Bug fixes

- **native:** make atob/btoa spec-compliant ([#142](https://github.com/mikrojs/mikro/pull/142))

### Other

- **docs:** fix typing in withUnload twoslash example ([#168](https://github.com/mikrojs/mikro/pull/168))
- **native:** cover withUnload unload-on-throw path ([#167](https://github.com/mikrojs/mikro/pull/167))
- **e2e:** switch from httpbin to httpbingo ([#166](https://github.com/mikrojs/mikro/pull/166))
- remove redundant maturity period configuration and sync notes ([#163](https://github.com/mikrojs/mikro/pull/163))
- **deps:** update dependency taze to v19.14.1 ([#161](https://github.com/mikrojs/mikro/pull/161))
- **deps:** update dependency lefthook to v2.1.9 ([#160](https://github.com/mikrojs/mikro/pull/160))
- **deps:** update pnpm to v11.5.0 ([#156](https://github.com/mikrojs/mikro/pull/156))
- **deps:** update pnpm to v11.4.0 ([#151](https://github.com/mikrojs/mikro/pull/151))
- **deps:** update dependency terser to v5.48.0 ([#149](https://github.com/mikrojs/mikro/pull/149))
- **deps:** update dependency wrangler to v4.95.0 ([#150](https://github.com/mikrojs/mikro/pull/150))
- **deps:** update dependency oxfmt to ^0.52.0 ([#148](https://github.com/mikrojs/mikro/pull/148))
- **deps:** update dependency npm to v11.16.0 ([#147](https://github.com/mikrojs/mikro/pull/147))
- **deps:** update dependency @shikijs/vitepress-twoslash to v4.1.0 ([#145](https://github.com/mikrojs/mikro/pull/145))
- **deps:** update dependency unbarrelify to v1.1.2 ([#143](https://github.com/mikrojs/mikro/pull/143))
- **deps:** update dependency vue to v3.5.35 ([#144](https://github.com/mikrojs/mikro/pull/144))
- **deps:** update dependency tsx to v4.22.3 ([#128](https://github.com/mikrojs/mikro/pull/128))
- **deps:** update dependency knip to v6.14.2 ([#140](https://github.com/mikrojs/mikro/pull/140))
- **deps:** update cloudflare/wrangler-action action to v4 ([#91](https://github.com/mikrojs/mikro/pull/91))
- **deps:** update dependency semver to v7.8.1 ([#66](https://github.com/mikrojs/mikro/pull/66))
- **deps:** update dependency lefthook to v2.1.8 ([#141](https://github.com/mikrojs/mikro/pull/141))
- **deps:** update dependency ink to v7.0.4 ([#138](https://github.com/mikrojs/mikro/pull/138))
- **deps:** update dependency @types/node to v24.12.4 ([#63](https://github.com/mikrojs/mikro/pull/63))
- **deps:** update dependency eslint to v10.4.0 ([#119](https://github.com/mikrojs/mikro/pull/119))
- **deps:** update dependency @sveltejs/acorn-typescript to v1.0.10 ([#135](https://github.com/mikrojs/mikro/pull/135))
- **deps:** update typescript-eslint monorepo to v8.60.0 ([#47](https://github.com/mikrojs/mikro/pull/47))
- **deps:** update dependency eslint-plugin-package-json to v1 ([#129](https://github.com/mikrojs/mikro/pull/129))
- expand abbreviations, improve clarity and consistency across guides ([#139](https://github.com/mikrojs/mikro/pull/139))
- **deps:** update dependency @types/react to v19.2.15 ([#137](https://github.com/mikrojs/mikro/pull/137))
- **deps:** update dependency @swc/core to v1.15.40 ([#136](https://github.com/mikrojs/mikro/pull/136))
- **deps:** update zizmorcore/zizmor-action action to v0.5.6 ([#121](https://github.com/mikrojs/mikro/pull/121))
- **deps:** update dependency vite to v8.0.14 ([#81](https://github.com/mikrojs/mikro/pull/81))

## 0.8.0 (2026-05-21)

### Breaking changes

- **sleep:** split wakeup sources by sleep mode and auto-conf RTC pulls ([#124](https://github.com/mikrojs/mikro/pull/124))
- **firmware:** drop tls 1.3 to shrink mbedtls handshake heap ([#115](https://github.com/mikrojs/mikro/pull/115))

### Features

- **cli:** add shell completion with live serial-port suggestions ([#125](https://github.com/mikrojs/mikro/pull/125))

### Bug fixes

- **sleep:** pick chip-appropriate ext1 wakeup enum ([#131](https://github.com/mikrojs/mikro/pull/131))
- **sleep:** flush logfile before deep sleep reboot ([#130](https://github.com/mikrojs/mikro/pull/130))
- **cli:** inherit tsx loading in workspace subprocesses ([#123](https://github.com/mikrojs/mikro/pull/123))
- **cli:** set tsx to use mikrojs tsconfig ([#116](https://github.com/mikrojs/mikro/pull/116))

### Other

- **deps:** upgrade quickjs-ng to v0.15.0 ([#133](https://github.com/mikrojs/mikro/pull/133))
- add socket.yml ignoring package.json under test fixture ([#132](https://github.com/mikrojs/mikro/pull/132))
- update seeed studio xiao esp32-c5 product link ([#127](https://github.com/mikrojs/mikro/pull/127))
- **deps:** update dependency knip to v6.14.1 ([#126](https://github.com/mikrojs/mikro/pull/126))
- improve ux for device connection and troubleshooting ([#122](https://github.com/mikrojs/mikro/pull/122))
- **deps:** update dependency oxfmt to ^0.50.0 ([#120](https://github.com/mikrojs/mikro/pull/120))
- **deps:** update dependency wrangler to v4.92.0 ([#118](https://github.com/mikrojs/mikro/pull/118))
- **deps:** update dependency knip to v6.14.0 ([#117](https://github.com/mikrojs/mikro/pull/117))
- make fmt hook tolerate all-ignored input ([#113](https://github.com/mikrojs/mikro/pull/113))
- **cli:** run mikro from TypeScript source in workspace ([#112](https://github.com/mikrojs/mikro/pull/112))
- migrate tsx to catalog dependency ([#114](https://github.com/mikrojs/mikro/pull/114))
- **deps:** update dependency taze to v19.12.0 ([#110](https://github.com/mikrojs/mikro/pull/110))

## 0.7.0 (2026-05-15)

### Breaking changes

- **runtime:** yield Result from streaming APIs ([#103](https://github.com/mikrojs/mikro/pull/103))
- **runtime:** always restart on uncaught error ([#93](https://github.com/mikrojs/mikro/pull/93))
- **runtime:** add on-device file logging via `mikro logs pull` ([#92](https://github.com/mikrojs/mikro/pull/92))

### Features

- **docs:** improve vitepress theme ([#101](https://github.com/mikrojs/mikro/pull/101))
- **create-mikrojs:** scaffold with TS only, mikro.config.ts and prettier defaults ([#97](https://github.com/mikrojs/mikro/pull/97))
- **cli:** quiet `mikro flash` output and show next steps ([#94](https://github.com/mikrojs/mikro/pull/94))

### Bug fixes

- **release:** scope mikrodroid token to pull-requests for PR endpoints ([#109](https://github.com/mikrojs/mikro/pull/109))
- **runtime:** unhang uart.read() when end() races a pending next() ([#106](https://github.com/mikrojs/mikro/pull/106))
- **docs:** make brand hairline span the full navbar width ([#102](https://github.com/mikrojs/mikro/pull/102))

### Other

- **deps:** update dependency @clack/prompts to v1.4.0 ([#87](https://github.com/mikrojs/mikro/pull/87))
- **workflows:** add zizmor audit and harden workflows ([#107](https://github.com/mikrojs/mikro/pull/107))
- **deps:** update dependency tsx to v4.22.0 ([#108](https://github.com/mikrojs/mikro/pull/108))
- **e2e:** run sim suite on pre-commit and CI ([#105](https://github.com/mikrojs/mikro/pull/105))
- **deps:** update dependency wrangler to v4.91.0 ([#104](https://github.com/mikrojs/mikro/pull/104))
- **deps:** update dependency tsx to v4.21.1 ([#100](https://github.com/mikrojs/mikro/pull/100))
- remove .envrc file ([#99](https://github.com/mikrojs/mikro/pull/99))
- **deps:** update dependency ink to v7.0.3 ([#96](https://github.com/mikrojs/mikro/pull/96))
- **deps:** update pnpm to v11.1.2 ([#98](https://github.com/mikrojs/mikro/pull/98))
- **deps:** update dependency publint to v0.3.21 ([#95](https://github.com/mikrojs/mikro/pull/95))
- **deps:** update actions/create-github-app-token digest to bcd2ba4 ([#86](https://github.com/mikrojs/mikro/pull/86))
- **deps:** update pnpm/action-setup digest to 0e279bb ([#76](https://github.com/mikrojs/mikro/pull/76))
- **deps:** update pnpm to v11.1.1 ([#84](https://github.com/mikrojs/mikro/pull/84))
- **deps:** update dependency knip to v6.13.1 ([#90](https://github.com/mikrojs/mikro/pull/90))
- **deps:** update dependency knip to v6.13.0 ([#89](https://github.com/mikrojs/mikro/pull/89))
- **deps:** update dependency wrangler to v4.90.1 ([#88](https://github.com/mikrojs/mikro/pull/88))
- **deps:** update dependency oxfmt to ^0.49.0 ([#83](https://github.com/mikrojs/mikro/pull/83))

## 0.6.1 (2026-05-11)

### Bug fixes

- **repl:** suspend microtasks while paused so user JS can't race deploy ([#77](https://github.com/mikrojs/mikro/pull/77))

### Other

- **deps:** update dependency ink to v7.0.2 ([#48](https://github.com/mikrojs/mikro/pull/48))
- **deps:** update dependency react to v19.2.6 ([#54](https://github.com/mikrojs/mikro/pull/54))
- fix(firmware): halve TLS inbound buffer to free internal SRAM ([#78](https://github.com/mikrojs/mikro/pull/78))
- **workflows:** drop blacksmith for github-hosted runners ([#79](https://github.com/mikrojs/mikro/pull/79))

## 0.6.0 (2026-05-10)

### Breaking changes

- replace .on/.off with Observable streams ([#70](https://github.com/mikrojs/mikro/pull/70))
- **wifi:** drive country and hostname from mikro.config.ts ([#73](https://github.com/mikrojs/mikro/pull/73))

### Features

- **config:** reject mikrojs/* imports in mikro.config.ts ([#74](https://github.com/mikrojs/mikro/pull/74))
- **firmware:** add ESP32-C5 chip support ([#72](https://github.com/mikrojs/mikro/pull/72))
- **runtime:** allocate QuickJS heap from PSRAM by default ([8269c3f](https://github.com/mikrojs/mikro/commit/8269c3f61a48999a3948c8e05d6e6e3d82b69558))
- **sys:** expose internal-SRAM stats to spot hidden TLS pressure ([8f0cbe3](https://github.com/mikrojs/mikro/commit/8f0cbe31aef247a7d69a6dda9ca8acd01d09fb34))

### Bug fixes

- **observable:** pin operator types so twoslash infers through pipe ([#75](https://github.com/mikrojs/mikro/pull/75))
- **firmware:** halve TLS inbound buffer to free internal SRAM ([4a2ec0a](https://github.com/mikrojs/mikro/commit/4a2ec0ac2dcdde5b5c764ee9c908e4501903d098))

### Other

- **deps:** update pnpm/action-setup digest to 91ab88e ([#62](https://github.com/mikrojs/mikro/pull/62))
- upgrade esp-idf minimum version to 6.0.1 ([#68](https://github.com/mikrojs/mikro/pull/68))

## 0.5.1 (2026-05-10)

### Other

- **deps:** update dependency knip to v6.12.2 ([#67](https://github.com/mikrojs/mikro/pull/67))
- **deps:** update pnpm to v11.0.9 ([#46](https://github.com/mikrojs/mikro/pull/46))
- **deps:** update dependency npm to v11.14.1 ([#65](https://github.com/mikrojs/mikro/pull/65))
- **deps:** update dependency publint to v0.3.20 ([#64](https://github.com/mikrojs/mikro/pull/64))
- **deps:** update dependency vite to v8.0.11 ([#57](https://github.com/mikrojs/mikro/pull/57))
- **deps:** update dependency wrangler to v4.90.0 ([#61](https://github.com/mikrojs/mikro/pull/61))
- **deps:** update dependency knip to v6.12.1 ([#60](https://github.com/mikrojs/mikro/pull/60))
- **deps:** update dependency terser to v5.47.1 ([#59](https://github.com/mikrojs/mikro/pull/59))
- **deps:** update dependency terser to v5.47.0 ([#58](https://github.com/mikrojs/mikro/pull/58))
- **deps:** update dependency npm to v11.14.0 ([#56](https://github.com/mikrojs/mikro/pull/56))
- **deps:** update dependency knip to v6.12.0 ([#55](https://github.com/mikrojs/mikro/pull/55))
- **deps:** update dependency @types/estree to v1.0.9 ([#53](https://github.com/mikrojs/mikro/pull/53))
- **deps:** update dependency vue to v3.5.34 ([#52](https://github.com/mikrojs/mikro/pull/52))
- **deps:** update dependency wrangler to v4.88.0 ([#51](https://github.com/mikrojs/mikro/pull/51))
- **deps:** update dependency oxfmt to ^0.48.0 ([#50](https://github.com/mikrojs/mikro/pull/50))
- **deps:** update dependency publint to v0.3.19 ([#49](https://github.com/mikrojs/mikro/pull/49))
- **deps:** update dependency @swc/core to v1.15.33 ([#45](https://github.com/mikrojs/mikro/pull/45))
- **deps:** update pnpm to v11.0.4 ([#33](https://github.com/mikrojs/mikro/pull/33))
- **deps:** update pnpm/action-setup action to v6 ([#44](https://github.com/mikrojs/mikro/pull/44))
- **deps:** update dependency wrangler to v4.87.0 ([#43](https://github.com/mikrojs/mikro/pull/43))
- **deps:** update dependency oxfmt to ^0.47.0 ([#42](https://github.com/mikrojs/mikro/pull/42))
- **deps:** update dependency knip to v6.11.0 ([#41](https://github.com/mikrojs/mikro/pull/41))
- **deps:** update dependency eslint to v10.3.0 ([#36](https://github.com/mikrojs/mikro/pull/36))
- **deps:** update dependency globals to v17.6.0 ([#38](https://github.com/mikrojs/mikro/pull/38))
- **deps:** update dependency @clack/prompts to v1.3.0 ([#35](https://github.com/mikrojs/mikro/pull/35))
- **deps:** update typescript-eslint monorepo to v8.59.1 ([#34](https://github.com/mikrojs/mikro/pull/34))
- **deps:** update dependency knip to v6.10.0 ([#39](https://github.com/mikrojs/mikro/pull/39))
- **renovate:** minReleaseAge + enable automerge for dev deps ([#37](https://github.com/mikrojs/mikro/pull/37))
- **deps:** update pnpm to v11.0.3 ([#32](https://github.com/mikrojs/mikro/pull/32))
- **deps:** update dependency eslint-plugin-package-json to v0.91.2 ([#30](https://github.com/mikrojs/mikro/pull/30))
- **deps:** update dependency @swc/core to v1.15.33 ([#29](https://github.com/mikrojs/mikro/pull/29))
- Configure Renovate ([#27](https://github.com/mikrojs/mikro/pull/27))

## 0.5.0 (2026-05-02)

### Breaking changes

- **cli:** make env vars secret by default ([9b7bf7c](https://github.com/mikrojs/mikro/commit/9b7bf7c50b612d1336446d75c5e2eb4406a48169))

### Features

- add UDP datagram socket support with IPv4/IPv6 and multicast ([#26](https://github.com/mikrojs/mikro/pull/26))
- **releaser:** add --breaking-is-minor-on-0x for pre-major safety ([f5a1882](https://github.com/mikrojs/mikro/commit/f5a1882f155803db4666fbf58ee8748908d57965))
- **examples:** standardize .env.example across examples + scaffold ([f05f154](https://github.com/mikrojs/mikro/commit/f05f154e5b1f2ac93d3e5e15ccafd08222a46f07))

### Bug fixes

- **releaser:** drop +SHA build metadata that breaks provenance ([d226812](https://github.com/mikrojs/mikro/commit/d22681240bf032e7bf0ecb338198032fad460269))
- **release:** bump minor on breaking for pr releases too ([205e9c6](https://github.com/mikrojs/mikro/commit/205e9c6dde34856bca8759145033b7b9e14a3872))
- **releaser:** include !-bang breaking commits in changelog ([8a7f205](https://github.com/mikrojs/mikro/commit/8a7f205ea60ef57b5493e30350d10b796028a143))
- **test:** format Result errors with no message field ([d0cb080](https://github.com/mikrojs/mikro/commit/d0cb08010181de8d2aab3881248321ecc6a523a9))

### Other

- **releaser:** shorten pr-preview version to bare g\<sha\> ([12c8f45](https://github.com/mikrojs/mikro/commit/12c8f452cacd40c64d5a051012d8af2383f378ad))
- **release:** cap pre-major bumps in mikrojs's own release flow ([6e63e29](https://github.com/mikrojs/mikro/commit/6e63e295eb76e7c7fcf277f9a1e7436a4566982b))

## 0.4.2 (2026-04-30)

### Bug fixes

- use github-hosted runner for npm provenance signing ([58380a4](https://github.com/mikrojs/mikro/commit/58380a4d268ee87a0f2302456018a74ab01013e3))

### Other

- **ci:** publish release pr as non-draft by default ([da6f6a2](https://github.com/mikrojs/mikro/commit/da6f6a24438fb71ac079f38211d42be858210529))
- **release:** publish v0.4.1 ([#22](https://github.com/mikrojs/mikro/pull/22))
- upgrade to pnpm@11 + disable builds for native binary packages ([#23](https://github.com/mikrojs/mikro/pull/23))
- **release:** switch to npm OIDC trusted publishing ([d631ded](https://github.com/mikrojs/mikro/commit/d631ded3e0c895a82e1e5040a508509a160e59cb))

## 0.4.1 (2026-04-29)

### Other

- upgrade to pnpm@11 + disable builds for native binary packages ([#23](https://github.com/mikrojs/mikro/pull/23))
- **release:** switch to npm OIDC trusted publishing ([d631ded](https://github.com/mikrojs/mikro/commit/d631ded3e0c895a82e1e5040a508509a160e59cb))

## 0.4.0 (2026-04-27)

### Features

- add error state indicator and use cli version in simulator ready message ([23a8ec2](https://github.com/mikrojs/mikro/commit/23a8ec2c0778529ef18cdc98bcadaaa427122d29))

## 0.3.2 (2026-04-27)

### Bug fixes

- **release:** attribute release-side effects to mikrodroid[bot] ([1fc499a](https://github.com/mikrojs/mikro/commit/1fc499ad2bb5f973db69bdfecb765cf1c0717abd))
- correct logo alignment by changing connector character ([a2654d2](https://github.com/mikrojs/mikro/commit/a2654d284cbe96502986680440fc945f9583de66))

### Other

- update github app token auth and improve release asset handling ([882b32d](https://github.com/mikrojs/mikro/commit/882b32d6b558a3b23c52e400cbeb20978cb32083))
- clarify early development status and improve feature descriptions ([f953b4d](https://github.com/mikrojs/mikro/commit/f953b4d9aa58001df3778fd6acfb66220ae1c07a))
- **release:** publish v0.3.1 ([#19](https://github.com/mikrojs/mikro/pull/19))

## 0.3.1 (2026-04-27)

### Bug fixes

- **release:** attribute release-side effects to mikrodroid[bot] ([1fc499a](https://github.com/mikrojs/mikro/commit/1fc499ad2bb5f973db69bdfecb765cf1c0717abd))
- correct logo alignment by changing connector character ([a2654d2](https://github.com/mikrojs/mikro/commit/a2654d284cbe96502986680440fc945f9583de66))

## 0.3.0 (2026-04-27)

### Features

- **release:** create GitHub Release with install instructions and firmware assets ([5654912](https://github.com/mikrojs/mikro/commit/5654912591df499dd0080a4c3956bde9a13cc174))

### Bug fixes

- **release:** track canonical version in workspace root package.json ([4760f46](https://github.com/mikrojs/mikro/commit/4760f46ba46177af8c640d8a0ace87b9c87a09a0))
- **release:** escape angle brackets in commit subjects ([a7b17d5](https://github.com/mikrojs/mikro/commit/a7b17d5e1c781eb65ad5514f11440c8420f6c8bf))
- **release:** make github-release idempotent and loud-fail on missing changelog ([bf39aee](https://github.com/mikrojs/mikro/commit/bf39aeecf5da77bf4f4dc41fd75289f9bd6e7a03))
- **release:** grant pull-requests:read so plan can detect release-PR merges ([989f177](https://github.com/mikrojs/mikro/commit/989f17799e4a52975bd576dc960e1e1045a66f0e))
- **release:** trigger on push so status lands on main's commit ([a9535ae](https://github.com/mikrojs/mikro/commit/a9535aeb227c7452ff05cdc3ee5d2c69ac0e38a2))

### Other

- **release:** mention GitHub Release step in rolling release PR body ([6f49a04](https://github.com/mikrojs/mikro/commit/6f49a040e5e4700a495015f6b77b8233b32fdd2b))
- **deps:** bump ratchet-pinned action SHAs ([8be98ce](https://github.com/mikrojs/mikro/commit/8be98ce9c48de239aeb5097e883bbc82e651e189))
- **ci:** migrate workflows to Blacksmith runners ([#17](https://github.com/mikrojs/mikro/pull/17))

## 0.2.0 (2026-04-27)

### Features

- **release:** replace release-please with @repo/releaser CLI ([#14](https://github.com/mikrojs/mikro/pull/14))

### Bug fixes

- **release:** build eslint-plugin before create-PR commits ([d635883](https://github.com/mikrojs/mikro/commit/d635883d6bfee09041fe369dd05ccd45446bf8f3))
- **cli:** surface firmware-incompat error in REPL handshake ([e291c4b](https://github.com/mikrojs/mikro/commit/e291c4b144e8db17f507ccbc5c79ef588f584a1e))
- **cli:** suppress troubleshooting on self-explanatory errors ([aaad5f2](https://github.com/mikrojs/mikro/commit/aaad5f2b8dda79baa1ddfb490ad274f2c25fc7fa))
- **cli:** accept prerelease firmware versions in compat check ([c924677](https://github.com/mikrojs/mikro/commit/c9246776b4319518fcf56d54247958f6004ee56b))

### Other

- **sys:** document version export from mikrojs/sys ([94a39dd](https://github.com/mikrojs/mikro/commit/94a39dd34fef47982df87d05a8fcf8b31a2ac218))

## [0.0.7](https://github.com/mikrojs/mikro/compare/mikrojs@0.0.8...mikrojs@0.0.7) (2026-04-26)


### Features

* **cli:** notify users of new mikro versions ([53b56f8](https://github.com/mikrojs/mikro/commit/53b56f83f9befdbbfe01f6f2c1b9c4a0cd378d81))
* **cli:** show update notice when device firmware lags CLI ([1fed116](https://github.com/mikrojs/mikro/commit/1fed116b0cd48b7829e9409bb379db287570c371))
* refactor sim dev command to use shared devSession state machine ([4012cb9](https://github.com/mikrojs/mikro/commit/4012cb9a70a05a343e186f2a12d797ca291e2c50))
* **release:** bootstrap first release ([6a55e28](https://github.com/mikrojs/mikro/commit/6a55e284fb7e3739282d727703afa3c856377ebe))
* **sim:** persist nvs_kv across mikro sim dev restarts ([7b3fb24](https://github.com/mikrojs/mikro/commit/7b3fb24723c121e9c73155a9ec2fdae867b391a4))


### Bug Fixes

* **cli:** make flash --from=&lt;sha&gt; work for release commits ([1ffc233](https://github.com/mikrojs/mikro/commit/1ffc23332aa7404b7e3cf730e67e77163fe8e4ec))
* **cli:** resume ready handshake after Ctrl+R restart ([7d29770](https://github.com/mikrojs/mikro/commit/7d29770de25c62b6f812ab3704f8b8694c56f2d4))
* **cli:** use kebab-case esptool flags to silence deprecation warnings ([5e3657a](https://github.com/mikrojs/mikro/commit/5e3657a4dc79d590c5c520dcd07287020b9380ac))


### Miscellaneous Chores

* **release:** force release main ([9f56d94](https://github.com/mikrojs/mikro/commit/9f56d9467459a593973e21eee9f1883d9d7e49af))
* **release:** force release main ([7a9cc21](https://github.com/mikrojs/mikro/commit/7a9cc21fa3706f86c641ce5587e3f56af87b9ef6))

## [0.0.8](https://github.com/mikrojs/mikro/compare/mikrojs-v0.0.7...mikrojs-v0.0.8) (2026-04-26)


### Features

* refactor sim dev command to use shared devSession state machine ([4012cb9](https://github.com/mikrojs/mikro/commit/4012cb9a70a05a343e186f2a12d797ca291e2c50))
* **sim:** persist nvs_kv across mikro sim dev restarts ([7b3fb24](https://github.com/mikrojs/mikro/commit/7b3fb24723c121e9c73155a9ec2fdae867b391a4))


### Bug Fixes

* **cli:** make flash --from=&lt;sha&gt; work for release commits ([1ffc233](https://github.com/mikrojs/mikro/commit/1ffc23332aa7404b7e3cf730e67e77163fe8e4ec))
* **cli:** resume ready handshake after Ctrl+R restart ([7d29770](https://github.com/mikrojs/mikro/commit/7d29770de25c62b6f812ab3704f8b8694c56f2d4))
* **cli:** use kebab-case esptool flags to silence deprecation warnings ([5e3657a](https://github.com/mikrojs/mikro/commit/5e3657a4dc79d590c5c520dcd07287020b9380ac))

## [0.0.7](https://github.com/mikrojs/mikro/compare/mikrojs-v0.0.6...mikrojs-v0.0.7) (2026-04-25)


### Miscellaneous Chores

* **release:** force release main ([9f56d94](https://github.com/mikrojs/mikro/commit/9f56d9467459a593973e21eee9f1883d9d7e49af))

## [0.0.6](https://github.com/mikrojs/mikro/compare/mikrojs-v0.0.5...mikrojs-v0.0.6) (2026-04-25)


### Miscellaneous Chores

* **release:** force release main ([7a9cc21](https://github.com/mikrojs/mikro/commit/7a9cc21fa3706f86c641ce5587e3f56af87b9ef6))

## [0.0.5](https://github.com/mikrojs/mikro/compare/mikrojs-v0.0.4...mikrojs-v0.0.5) (2026-04-25)


### Miscellaneous Chores

* **mikrojs:** Synchronize core versions

## [0.0.4](https://github.com/mikrojs/mikro/compare/mikrojs-v0.0.3...mikrojs-v0.0.4) (2026-04-25)


### Miscellaneous Chores

* **mikrojs:** Synchronize core versions

## [0.0.3](https://github.com/mikrojs/mikro/compare/mikrojs-v0.0.2...mikrojs-v0.0.3) (2026-04-25)


### Miscellaneous Chores

* **mikrojs:** Synchronize core versions

## [0.0.2](https://github.com/mikrojs/mikro/compare/mikrojs-v0.0.1...mikrojs-v0.0.2) (2026-04-25)


### Miscellaneous Chores

* **mikrojs:** Synchronize core versions

## 0.0.1 (2026-04-25)


### Features

* **release:** bootstrap first release ([6a55e28](https://github.com/mikrojs/mikro/commit/6a55e284fb7e3739282d727703afa3c856377ebe))
