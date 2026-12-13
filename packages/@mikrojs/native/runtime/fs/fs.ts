import {open} from 'native:mikro/fs'
import {err, ok} from 'native:mikro/result'

import type {Result} from '../result/types.ts'
import type {FSError, ReadStreamOptions} from './types.ts'

// native:mikro/fs emits typed FSError variants directly (see mik__fs_err_result
// in src/fs.cpp), including the `path` field for path-level operations, so the
// path operations are the native functions. The public signatures are in
// types.ts.
export {
  exists,
  mkdir,
  readDir,
  readFile,
  rename,
  rmdir,
  stat,
  unlink,
  writeFile,
} from 'native:mikro/fs'

export function readStream(
  path: string,
  options?: ReadStreamOptions,
): Result<AsyncIterable<Result<Uint8Array, FSError>>, FSError> {
  const openResult = open(path)
  if (!openResult.ok) return openResult
  const fh = openResult.value
  const chunkSize = options?.chunkSize ?? 512

  async function* iterate(): AsyncIterable<Result<Uint8Array, FSError>> {
    try {
      while (true) {
        const r = fh.read(chunkSize)
        if (!r.ok) {
          // Handle-level errors (BadFileDescriptor, Unknown) don't carry a
          // path from the native side. Path-aware variants are decorated
          // here so consumers see the original readStream context.
          const e = r.error
          yield e.name === 'BadFileDescriptor' || e.name === 'Unknown' ? err(e) : err({...e, path})
          return
        }
        if (r.value === undefined) break
        yield ok(r.value)
      }
    } finally {
      fh.close()
    }
  }

  return ok(iterate())
}
