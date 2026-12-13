`request()` rejects with a TypeError when `body` is not a string or a `Uint8Array`. An `ArrayBuffer` body used to be dropped without an error. `undefined` and `null` still mean no body.
