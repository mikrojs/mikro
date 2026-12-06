import {noBigInt} from './rules/no-bigint.ts'
import {noDeviceImportsInConfig} from './rules/no-device-imports-in-config.ts'
import {noDotCatch} from './rules/no-dot-catch.ts'
import {noEval} from './rules/no-eval.ts'
import {noIntl} from './rules/no-intl.ts'
import {noPackageJsonImport} from './rules/no-package-json-import.ts'
import {noPromiseReject} from './rules/no-promise-reject.ts'
import {noSparseArrays} from './rules/no-sparse-arrays.ts'
import {noTemporal} from './rules/no-temporal.ts'
import {noThrow} from './rules/no-throw.ts'
import {noTryCatch} from './rules/no-try-catch.ts'
import {noUnhandledResult} from './rules/no-unhandled-result.ts'
import {noUnsafeBuiltins} from './rules/no-unsafe-builtins.ts'
import {noUntracedFileRead} from './rules/no-untraced-file-read.ts'
import {preferTsExtension} from './rules/prefer-ts-extension.ts'

const plugin = {
  meta: {
    name: '@mikrojs/eslint-plugin',
    version: '0.0.0',
  },
  rules: {
    'no-unhandled-result': noUnhandledResult,
    'no-throw': noThrow,
    'no-unsafe-builtins': noUnsafeBuiltins,
    'no-try-catch': noTryCatch,
    'no-promise-reject': noPromiseReject,
    'no-dot-catch': noDotCatch,
    'no-eval': noEval,
    'no-intl': noIntl,
    'no-bigint': noBigInt,
    'no-temporal': noTemporal,
    'no-sparse-arrays': noSparseArrays,
    'no-device-imports-in-config': noDeviceImportsInConfig,
    'no-package-json-import': noPackageJsonImport,
    'no-untraced-file-read': noUntracedFileRead,
    // Opt-in: not in `recommended`.
    'prefer-ts-extension': preferTsExtension,
  },
  configs: {} as Record<string, unknown[]>,
}

// Self-referencing: configs reference the plugin object.
// Type-aware rules require a parser (typescript-eslint) configured by the
// consumer; this config only registers @mikrojs/* rules.
Object.assign(plugin.configs, {
  recommended: [
    {
      files: ['**/*.ts', '**/*.tsx'],
      plugins: {
        '@mikrojs': plugin,
      },
      rules: {
        '@mikrojs/no-unhandled-result': 'error',
        '@mikrojs/no-throw': 'error',
        '@mikrojs/no-unsafe-builtins': 'error',
        '@mikrojs/no-try-catch': 'error',
        '@mikrojs/no-promise-reject': 'error',
        '@mikrojs/no-dot-catch': 'error',
        '@mikrojs/no-eval': 'error',
        '@mikrojs/no-intl': 'error',
        '@mikrojs/no-bigint': 'error',
        '@mikrojs/no-temporal': 'error',
        '@mikrojs/no-sparse-arrays': 'warn',
        '@mikrojs/no-device-imports-in-config': 'error',
        '@mikrojs/no-package-json-import': 'error',
        '@mikrojs/no-untraced-file-read': 'warn',
      },
    },
  ],
})

export default plugin
