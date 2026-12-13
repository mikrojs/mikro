// The native validator, not mikro/schema's parse(): importing the facade would
// load the schema bytecode module for every kv user, schema option or not.
import {err, ok} from 'native:mikro/result'
import {validate} from 'native:mikro/schema'

import type {NativeError} from '../result/types.ts'

export const KVError = {
  StorageFull: (message: string) => ({name: 'StorageFull', message}) as const,
  EncodeFailed: (message: string) => ({name: 'EncodeFailed', message}) as const,
  WriteFailed: (message: string) => ({name: 'WriteFailed', message}) as const,
  ValidationFailed: (message: string, path: string) =>
    ({name: 'ValidationFailed', message, path}) as const,
  Unknown: (code: number, message: string) => ({name: 'Unknown', code, message}) as const,
}

/* Error codes from errors.h (MIK_ERR_BASE + 0xD0..0xD4) */
const KV_INVALID_KEY = 0x80d0
const KV_ENCODE = 0x80d1
const KV_TOO_LARGE = 0x80d2
const KV_STORAGE_FULL = 0x80d3
const KV_WRITE = 0x80d4

type NativeResult = {ok: true} | {ok: false; error: NativeError}

export type NativeKvFns = {
  get: (key: string) => unknown
  set: (key: string, value: unknown) => NativeResult
  remove: (key: string) => boolean
  /* void (rtc) or a native Result (nvs); unused by createValue */
  clear: () => unknown
  info: () => unknown
}

export function mapKvError(e: NativeError) {
  switch (e.code) {
    case KV_STORAGE_FULL:
    case KV_TOO_LARGE:
      return KVError.StorageFull(e.message)
    case KV_ENCODE:
    case KV_INVALID_KEY:
      return KVError.EncodeFailed(e.message)
    case KV_WRITE:
      return KVError.WriteFailed(e.message)
    default:
      return KVError.Unknown(e.code, e.message)
  }
}

export function makeCreateValue(native: NativeKvFns) {
  // Typed loosely; the storage interface overloads in types.ts give the types.
  return function createValue(key: string, options?: any): any {
    const schema = options?.schema
    const initialValue = options?.initialValue
    const hasInitialValue = options !== undefined && 'initialValue' in options
    const onReadError = options?.onReadError ?? (() => undefined)

    function doGet(): unknown {
      let v: unknown
      // Only the native read is guarded: a throw from validate() or from the
      // handler itself is a caller bug, and treating it as corruption would
      // delete data that read back fine.
      try {
        v = native.get(key)
      } catch (e) {
        // TypeError is the native's corruption marker (stored bytes that do
        // not decode): delete and heal. Anything else is a transient read
        // failure (nvs open/read starved of heap) — the stored value is
        // intact, so surface the error without touching it.
        if (e instanceof TypeError) {
          native.remove(key)
          const fallback = onReadError(e)
          if (fallback !== undefined) native.set(key, fallback)
          return fallback
        }
        return onReadError(e)
      }
      if (v === undefined) return hasInitialValue ? initialValue : undefined
      if (schema) {
        const result = validate(schema, v, '')
        // Schema mismatch: data decoded fine, don't delete it
        if (result !== null) return onReadError(result.error)
      }
      return v
    }

    function doDelete() {
      return native.remove(key) ? ok() : err(KVError.WriteFailed(`failed to delete key "${key}"`))
    }

    function doSet(value: unknown) {
      if (value === undefined) return doDelete()
      if (schema) {
        const result = validate(schema, value, '')
        if (result !== null) {
          return err(KVError.ValidationFailed(result.error.message, result.error.path))
        }
      }
      const result = native.set(key, value)
      if (!result.ok) return err(mapKvError(result.error))
      return ok(value)
    }

    return {
      get: doGet,
      set: doSet,
      update(updater: (value: any) => any) {
        return doSet(updater(doGet()))
      },
      delete: doDelete,
    }
  }
}
