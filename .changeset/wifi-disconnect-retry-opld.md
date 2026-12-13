`wifi.disconnect()` cancels a `connect()` that waits to retry. The pending `connect()` resolves with the error of its last attempt, instead of trying again after the delay.
