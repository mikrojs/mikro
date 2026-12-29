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
