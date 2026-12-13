In `mikro/udp`, a port past 65535 makes `bind()` throw a RangeError and `send()` a TypeError. Port 70000 used to become port 4464.
