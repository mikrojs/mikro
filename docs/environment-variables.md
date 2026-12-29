---
title: Environment Variables
description: Configure your app with environment variables and secrets
---

# Environment Variables

Environment variables let you configure your app without hardcoding values. On device, they're stored in [NVS](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-reference/storage/nvs_flash.html) and persist across reboots.

::: warning Storage is not encrypted
Environment variables are stored as plaintext in NVS flash. Anyone with physical access to the device can dump the flash and read them.
:::

## Reading environment variables

The `mikro/env` module provides explicit methods for reading environment variables:

```ts twoslash
import {env} from 'mikro/env'

// Required: panics if not set (catches typos and missing config early)
const ssid = env.require('WIFI_SSID')

// Optional: returns undefined if not set
const debug = env.get('DEBUG')

// Check if a variable is set
if (env.has('API_KEY')) {
  // ...
}
```

Environment variables are also available on `import.meta.env` as a standard frozen object. Accessing a missing key returns `undefined`:

```ts
const ssid = import.meta.env.WIFI_SSID // string | undefined
```

## Setting environment variables

### With `mikro env`

The `mikro env` command reads and writes environment variables directly on the connected device.

**Set a secret** (prompts for the value, never echoes to your terminal):

```sh
mikro env set API_KEY
Enter value for API_KEY: ********
```

**Set a non-secret** (visible in `env list`, safe to pass on the command line):

```sh
mikro env set API_URL https://api.example.com --no-secret
```

Passing a `VALUE` without `--no-secret` errors. This keeps secrets out of shell history and `ps` output.

**List all variables:**

```sh
mikro env list
```

Secret values are masked in the output; values marked `# @no-secret` in a `.env` file remain visible:

```
WIFI_SSID  MyNetwork
API_URL    ********
API_KEY    ********
```

**Delete a variable:**

```sh
mikro env delete API_URL
```

::: tip
Variable names can be up to 15 characters (NVS key limit). Use short, descriptive names like `WIFI_SSID`, `API_KEY`, `MQTT_HOST`.
:::

### With `.env` files

You can keep a set of variables in `.env` files and copy them to the device with [`--env-file`](#env-file). Without it, `mikro dev`, `mikro deploy` and `mikro test` load the files from the project root, but only report how they differ from the device. Files use standard dotenv format:

```sh
# .env
API_URL=https://api.example.com
API_KEY=sk-…

# Mark a value visible in `mikro env list` (e.g. for debugging):
# @no-secret
WIFI_SSID=MyNetwork
```

Every entry is treated as a secret by default. Add a `# @no-secret` comment line directly above an entry to mark just that one variable as visible in `mikro env list`. A blank line breaks the association.

#### Copying to the device {#env-file}

The device owns its variables: a deploy does not change them, so one you set with `mikro env set` stays. When the files and the device differ, the command says how:

```
$ mikro deploy
The device does not match .env:
  API_KEY  not on the device
  API_URL  different value or secret flag
  DEBUG    only on the device
To make it match, deleting DEBUG: mikro deploy --env-file .env
```

`--env-file FILE` makes the device's variables match the file as part of the deploy.

::: warning
`--env-file` **deletes** the variables that are not in the file, without asking. The device does not send secret values back, so a deleted secret can only be restored from your own copy.
:::

```sh
# Copy .env and deploy
mikro deploy --env-file .env

# Layer several files; a later file overrides an earlier one
mikro deploy --env-file .env --env-file .env.production
```

Only the files you name are read. A file without variables is an error, so it cannot empty the device.

The variables are written before the app is uploaded. If the upload or install then fails, the previous app stays, but reads the new variables from its next start.

`mikro dev --env-file` copies the file on the first deploy, and again on the next deploy after you edit it. A variable you set with `/env` in the console stays until then. Editing a file whose path starts with a dot, such as `.env`, does not start a deploy by itself.

To compare a secret, the CLI sends the value from `.env` and the device answers whether it is the same. A variable that is a secret on only one side counts as different. Older firmware cannot answer, so the CLI lists its secrets as "may differ".

[`MIKRO_ENV`](#mikro-env) is written on every deploy and is never deleted. A project without `.env` files gets no comparison.

The simulator copies the files on every run and deletes the variables that are not in them.

#### Precedence

Without `--env-file`, files are loaded in the order below and **merged per key**: a variable set in a later source overrides the same variable from an earlier one, while keys a later source doesn't mention are left untouched. The last source therefore has the highest priority.

1. `.env` (lowest priority)
2. `.env.<mode>`: where `<mode>` matches the `MIKRO_ENV` value that the command sets (see [Built-in variables](#mikro-env) below). For example: `.env.development` for `mikro dev` and `mikro sim profile`, `.env.production` for `mikro deploy`, `.env.test` for `mikro test`, and `.env.simulator` for `mikro sim dev`, `mikro sim deploy`, and `mikro sim test`.

Files that do not exist are skipped. `--env-file` replaces both files, on a device and in the simulator. Repeat it to layer several, the last one with the highest priority. It fails if the file does not exist.

`MIKRO_OTA_TOKEN` is stripped automatically when `.env` files are loaded, so workstation OTA registry credentials are never written to device NVS.

::: warning Never commit .env files
The `create-mikro` scaffold gitignores `.env*`. Commit `.env.example` instead to share the shape of the variables your project expects.
:::

#### Variable name limit

Names must be 15 characters or fewer. `--env-file` fails with a list of the names that are too long, and writes nothing. This is the [NVS key limit](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-reference/storage/nvs_flash.html) on device.

## Built-in variables

### `MIKRO_ENV`

The CLI automatically sets `MIKRO_ENV` based on the command being run:

| Command             | `MIKRO_ENV`   |
| ------------------- | ------------- |
| `mikro dev`         | `development` |
| `mikro deploy`      | `production`  |
| `mikro test`        | `test`        |
| `mikro sim dev`     | `simulator`   |
| `mikro sim deploy`  | `simulator`   |
| `mikro sim test`    | `simulator`   |
| `mikro sim profile` | `development` |

You can use this to change behavior based on the current environment:

```ts twoslash
import {env} from 'mikro/env'

if (env.get('MIKRO_ENV') === 'development') {
  // verbose logging, etc.
}
```

If you explicitly set `MIKRO_ENV` in your `.env` file, your value takes precedence over the default.

### `MIK_LOG_LEVEL`

Sets which log lines Mikro.js's native code prints on the device console, such as OTA check-in failures. The default is `warn`: errors and warnings print, and nothing below them.

```sh
mikro env set MIK_LOG_LEVEL info --no-secret
```

The value is one of `error`, `warn`, `info`, `debug` or `verbose`. The device reads it at boot, so restart the device after changing it. An unknown value leaves the default in place. Errors always print, whatever the level.

Each line names its level and the module it comes from:

```
[WARN] native:mikro/ota_client: ota: checkin failed: …
```

`info` also logs how much system and app heap is free at boot, which helps when an app runs out of memory.

This is separate from [`build.logLevel`](/config#buildloglevel) and `--loglevel`, which remove your app's `console` calls at build time.

## Secrets vs. regular variables

The `secret` flag describes the _intent_ of a value. It controls whether the value is shown in `mikro env list`. It does not change how or where the value is stored. All environment variables, secret or not, live in the same plaintext NVS storage and are equally available at runtime via [`mikro/env`](/api/env) and `import.meta.env`. See [Setting environment variables](#setting-environment-variables) above for how to mark values as secret or non-secret.

## Simulator

`mikro sim dev`, `mikro sim deploy`, and `mikro sim test` load `.env` and `.env.simulator` from the project root and copy them to the simulator, with the same precedence rules as the device commands. Sim env vars persist in `.mikro/nvs.json` and can be inspected or edited with `mikro sim env list|get|set|delete`.
